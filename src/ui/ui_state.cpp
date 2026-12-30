#include "ui/ui_state.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <string_view>
#include <system_error>
#include <utility>

#include "core/input/keys.hpp"
#include "core/limits.hpp"
#include "platform/clipboard.hpp"
#include "platform/path_text.hpp"
#include "drawing/tools/selection_handles.hpp"
#include "drawing/tools/selection_tool.hpp"
#include "drawing/tools/shape_tool.hpp"
#include "ui/defaults.hpp"
#include "ui/file_picker.hpp"
#include "ui/shortcuts.hpp"
#include "ui/slint_converters.hpp"
#include "util/diag/log.hpp"
#include "util/math.hpp"

namespace lsp {

namespace {

constexpr auto kDebugLagTick = std::chrono::milliseconds(5);
constexpr auto kDebugPublishInterval = std::chrono::milliseconds(500);
constexpr auto kDoubleClickWindow = std::chrono::milliseconds(400);
constexpr float kDoubleClickSlop = 4.0f;
constexpr int kGlyphBox = 26;

// Whether a shortcut still applies while text is typed. The other keys belong
// to the text box.
bool works_while_typing(ShortcutAction action) {
    switch (action) {
        case ShortcutAction::New:
        case ShortcutAction::Open:
        case ShortcutAction::Save:
        case ShortcutAction::SaveAs:
        case ShortcutAction::ToggleRulers:
        case ShortcutAction::ToggleGrid: return true;
        default: return false;
    }
}

class DirectCanvasAdapter final : public DirectCanvasHost {
public:
    explicit DirectCanvasAdapter(AppController& controller) : m_controller(controller) {}

    [[nodiscard]] bool wants_card() const noexcept override { return m_controller.options().wants_card(); }

    [[nodiscard]] bool adopt_shared_gpu(std::string* error) override {
        return m_controller.adopt_shared_gpu(error);
    }

    [[nodiscard]] TextureHandle read_display_texture(int level) override {
        return m_controller.read_display_texture(level);
    }

    [[nodiscard]] TextureHandle read_art_texture() override { return m_controller.read_art_texture(); }

    [[nodiscard]] TextureHandle read_display_texture_async(int level) override {
        return m_controller.read_display_texture_async(level);
    }

    [[nodiscard]] TextureHandle read_art_texture_async() override { return m_controller.read_art_texture_async(); }

    void wait_texture_sync(const TextureHandle& handle) override { m_controller.wait_texture_sync(handle); }

    void release_retired_textures() override { m_controller.release_retired_textures(); }

    void on_window_wait_changed(bool waiting) override { m_controller.input().window_waiting() = waiting; }

    void record_window_wait(Telemetry::Clock::duration duration) override {
        m_controller.telemetry().add(Step::WindowWait, duration);
    }

    void record_frame(Telemetry::Clock::duration duration) override {
        m_controller.telemetry().add(Step::Frame, duration);
    }

private:
    AppController& m_controller;
};

}  // namespace

UiState::UiState(AppWindow& window, AppController& controller)
    : m_window(window),
      m_messages(window),
      m_controller(controller),
      m_counters(controller.options().trace, controller.options().debug),
      m_diagnostics{controller.options().debug ? &m_debug_stats : nullptr, &m_counters},
      m_direct_host(std::make_unique<DirectCanvasAdapter>(controller)),
      m_canvas(std::make_unique<CanvasPresenter>(
          window, *m_direct_host, controller.document(), m_diagnostics,
          m_messages.preparing_canvas(), m_messages.canvas_preview_failed(),
          [this] { return live_stroke(); },
          [this] { m_controller.set_card_pictures(true); },
          [this](std::string reason) {
              m_dialogs.show_message(m_messages.canvas_not_from_card(), m_messages.localized(reason));
          })),
      m_colors(window,
               [this] {
                   sync_colors();
                   refresh();
               }),
      m_dialogs(
          window, controller, m_messages, [this] { return document_name(); }, [this] {
              commit_open_text();
              return save_document();
          },
          [this] { run_pending(); },
          [this](const DialogsController::Preferences& prefs) {
              m_colors.set_dark_mode(prefs.dark_mode);
              m_colors.set_material_palette(prefs.material_palette);
          },
          [this](const DialogsController::Preferences& prefs) { m_settings.save_preferences(prefs); },
          [this] {
              sync_colors();
              refresh();
          },
          [this](int width, int height) {
              const CanvasDocument& document = m_controller.document();
              if (width == document.width() && height == document.height()) return;
              commit_open_text();
              finish_shape();
              sync_colors();
              m_controller.resize_canvas(width, height,
                                         to_rgba(m_window.global<UserState>().get_secondary_color()));
              refresh();
          }),
      m_selection_overlay(window, controller, *m_canvas, m_diagnostics, [this] { return live_stroke(); }),
      m_text_overlay(window, controller, m_diagnostics, [this] {
          refresh(ViewDirty::TextOverlay | ViewDirty::Ants | ViewDirty::Hover | ViewDirty::Title);
      }),
      m_brush_sizes(window),
      m_settings(window, m_colors, m_dialogs, m_text_overlay, m_brush_sizes) {
    m_colors.init_palette();
    m_window.global<ShapeStyle>().on_restyle([this] { do_restyle_shape(); });
    m_window.global<ToolOptions>().on_brush_kind_picked([this] {
        m_brush_sizes.follow_kind();
        refresh(ViewDirty::Hover);
    });
    m_window.global<UserState>().on_tool_changed([this] {
        // A gesture under way is left to end as it would anyway.
        if (!m_controller.input().active()) refresh();
    });

    const auto show_view = [this](const ViewArea& area) {
        m_canvas->set_view(area, m_window.global<UserState>().get_zoom());
        m_selection_overlay.update_ants();
    };
    if (std::optional<EngineNotice> notice = m_controller.take_engine_notice()) {
        const std::string text = "Painting falls back to the processor.\n\n" + notice->detail;
        slint::invoke_from_event_loop(
            [this, text] { m_dialogs.show_message(m_messages.card_unusable(), m_messages.localized(text)); });
    }
    m_window.on_view_area_changed(show_view);
    show_view(m_window.get_view_area());
    m_window.on_canvas_zoom_changed([this](float zoom) { apply_zoom(zoom); });

    auto gallery = std::make_shared<slint::VectorModel<ShapeGlyph>>();
    for (const EShapeKind kind : kShapeGalleryOrder) {
        const ShapeId id = shape_from_slint(kind);
        const std::string commands = shape::gallery_commands(id, {0, 0, kGlyphBox, kGlyphBox});
        gallery->push_back(ShapeGlyph{slint::SharedString(commands), kind, shape::is_closed(id)});
    }
    m_window.global<ShapeGallery>().set_items(gallery);

    m_window.global<UserState>().on_pointer_down([this](float x, float y, bool secondary) {
        const auto& state = m_window.global<UserState>();
        if (m_text_overlay.text_open() && !m_text_overlay.grabs({x, y}, state.get_zoom()))
            m_text_overlay.commit_text(std::string(m_window.global<TextOverlay>().get_content()));
        sync_colors();
        sync_shape_style();
        auto& tool_options = m_window.global<ToolOptions>();
        m_controller.brush().size = std::max(1, round_to_int(tool_options.get_size()));
        m_controller.brush().shape =
            tool_options.get_brush_square() ? BrushShape::Square : BrushShape::Round;
        m_controller.brush().spacing = tool_options.get_brush_spacing();
        m_controller.brush().opacity =
            state.get_selected_tool() == ETool::BRUSH || state.get_selected_tool() == ETool::PENCIL
                ? std::clamp(tool_options.get_brush_alpha(), 0.01f, 1.0f)
                : 1.0f;
        m_controller.brush().kind = state.get_selected_tool() == ETool::BRUSH
                                        ? brush_from_slint(tool_options.get_brush_kind())
                                        : BrushKind::Brush;

        const ToolId tool = tool_from_slint(state.get_selected_tool());
        const auto now = std::chrono::steady_clock::now();
        const bool double_click =
            m_have_last_press && now - m_last_press < kDoubleClickWindow &&
            distance({x, y}, m_last_press_position) <= kDoubleClickSlop;
        m_have_last_press = true;
        m_last_press = now;
        m_last_press_position = {x, y};

        sync_zoom();
        m_pointer_history.mark();
        m_controller.input().pointer_down(tool, {x, y}, button_from(secondary));
        if (m_debug) m_debug_stats.stroke_begin(now, {x, y});
        if (double_click) m_controller.input().double_click(tool);

        const ColorPair& colors = m_controller.colors();
        state.set_primary_color(to_slint(colors.ink(PointerButton::Primary)));
        state.set_secondary_color(to_slint(colors.ink(PointerButton::Secondary)));
        refresh();
    });

    m_window.global<UserState>().on_pointer_move([this](float x, float y, bool shift) {
        sync_zoom();
        const DebugStats::Clock::time_point handler_began =
            m_debug ? DebugStats::Clock::now() : DebugStats::Clock::time_point{};
        const ToolId moved_tool = tool_from_slint(m_window.global<UserState>().get_selected_tool());
        const std::optional<ToolDescriptor> desc = m_controller.tool_descriptor(moved_tool);
        const bool stroke_tool = desc && desc->runs_off_ui_thread;
        if (stroke_tool && m_controller.input().active()) {
            const float per_pixel = m_window.global<UserState>().get_zoom() * m_window.window().scale_factor();
            if (per_pixel > 0.0f) {
                for (const Point2f& offset : m_pointer_history.recover()) {
                    m_diagnostics.bump(Counters::Recovered);
                    m_controller.input().pointer_move(
                        moved_tool, {x + offset.x / per_pixel, y + offset.y / per_pixel}, shift);
                }
            }
        }
        m_controller.input().pointer_move(moved_tool, {x, y}, shift);
        if (m_debug) m_debug_stats.pointer_event(handler_began, DebugStats::Clock::now(), {x, y});
        ViewDirty dirty = ViewDirty::All;
        if (moved_tool == m_last_tool) {
            if (stroke_tool) {
                dirty = m_controller.input().active()
                            ? (ViewDirty::Canvas | ViewDirty::Hover | ViewDirty::Title)
                            : ViewDirty::Hover;
            } else if (!m_controller.input().active()) {
                if (moved_tool == ToolId::Fill || moved_tool == ToolId::Dropper ||
                    moved_tool == ToolId::Magnify) {
                    dirty = ViewDirty::Hover;
                } else {
                    const SelectionTool* sel = m_controller.selection_tool();
                    const ShapeTool* shp = m_controller.shape_tool();
                    const bool lasso_open = sel != nullptr && !sel->preview_points().empty();
                    const bool shape_open = shp != nullptr && shp->preview().visible;
                    if (!lasso_open && !shape_open) dirty = ViewDirty::Hover | ViewDirty::Ants;
                }
            } else {
                dirty = ViewDirty::All & ~ViewDirty::Zoom;
            }
        }
        refresh_throttled(dirty);
    });

    m_window.global<UserState>().on_pointer_up([this](float x, float y, bool secondary) {
        sync_zoom();
        m_controller.input().pointer_up({x, y}, button_from(secondary));
        if (m_debug) m_debug_stats.stroke_end(DebugStats::Clock::now(), {x, y});
        refresh();
    });

    m_window.global<UserState>().on_pointer_cancel([this] {
        if (!m_controller.input().active()) return;
        m_controller.input().pointer_cancel();
        refresh();
    });

    m_window.global<UserState>().on_canvas_resize([this](float width, float height) {
        m_controller.resize_canvas(std::clamp(round_to_int(width), 1, kMaxCanvasDimension),
                                   std::clamp(round_to_int(height), 1, kMaxCanvasDimension),
                                   to_rgba(m_window.global<UserState>().get_secondary_color()));
        refresh();
    });

    m_window.global<UserState>().on_key_pressed([this](const slint::SharedString& text, bool ctrl, bool shift, bool alt) {
        if (std::string_view(text) == kKeyEscape && m_text_overlay.text_open()) {
            m_text_overlay.cancel_text();
            return;
        }
        if (m_controller.input().active()) {
            if (std::string_view(text) != kKeyEscape) return;
            // Escape always ends the gesture; one that had nothing to abandon
            // goes on to deselect, so it can never leave a selection behind.
            const bool abandoned = m_controller.input().cancel(
                tool_from_slint(m_window.global<UserState>().get_selected_tool()));
            refresh();
            if (abandoned) return;
        }
        const auto action = lookup_shortcut(std::string_view(text), ctrl, shift, alt);
        if (m_text_overlay.text_open()) {
            if (!action || !works_while_typing(*action)) return;
        } else {
            if (std::string_view(text) == kKeyEscape && m_controller.discard_floating()) {
                refresh();
                return;
            }
            const ShapeTool* shape_tool = m_controller.shape_tool();
            const bool shape_held = shape_tool != nullptr && shape_tool->preview().visible;
            m_controller.input().key(
                tool_from_slint(m_window.global<UserState>().get_selected_tool()), std::string_view(text));
            if (shape_held && !(shape_tool != nullptr && shape_tool->preview().visible)) {
                refresh();
                return;
            }
        }
        if (!action) return;
        sync_colors();
        switch (*action) {
            case ShortcutAction::Undo: m_controller.undo(); break;
            case ShortcutAction::Redo: m_controller.redo(); break;
            case ShortcutAction::Cut: m_controller.cut_selection(); break;
            case ShortcutAction::Copy: m_controller.copy_selection(); break;
            case ShortcutAction::Paste: do_paste(); break;
            case ShortcutAction::SelectAll: m_controller.select_all(); break;
            case ShortcutAction::Deselect: m_controller.clear_selection(); break;
            case ShortcutAction::Delete:
                if (m_controller.document().selection().active()) m_controller.delete_selection_contents();
                break;
            case ShortcutAction::New: do_file_new(); break;
            case ShortcutAction::Open: do_file_open(); break;
            case ShortcutAction::Save: (void)save_document(); break;
            case ShortcutAction::SaveAs: (void)save_document_as(); break;
            case ShortcutAction::ToggleRulers: {
                auto& state = m_window.global<UserState>();
                state.set_show_rulers(!state.get_show_rulers());
                break;
            }
            case ShortcutAction::ToggleGrid: {
                auto& state = m_window.global<UserState>();
                state.set_show_gridlines(!state.get_show_gridlines());
                break;
            }
            case ShortcutAction::ImageProperties: m_dialogs.open_image_properties(); break;
        }
        refresh();
    });

    m_window.global<UserState>().on_select_shape([this](ESelectionType type) {
        m_controller.set_selection_shape(shape_from_slint(type));
        m_window.global<UserState>().set_selection_type(type);
    });
    m_window.global<UserState>().on_select_all([this] { m_controller.select_all(); refresh(); });
    m_window.global<UserState>().on_invert_selection([this] { m_controller.invert_selection(); refresh(); });
    m_window.global<UserState>().on_clear_selection([this] { m_controller.clear_selection(); refresh(); });
    m_window.global<UserState>().on_toggle_transparent_selection([this] {
        auto& state = m_window.global<UserState>();
        const bool on = !state.get_transparent_selection();
        state.set_transparent_selection(on);
        sync_colors();
        m_controller.set_transparent_selection(on);
        refresh();
    });
    m_window.global<UserState>().on_delete_selection([this] {
        sync_colors();
        m_controller.delete_selection_contents();
        refresh();
    });
    m_window.global<UserState>().on_invert_selection_colors([this] {
        m_controller.invert_colors();
        refresh();
    });
    m_window.global<UserState>().on_crop_to_selection([this] { m_controller.crop_to_selection(); refresh(); });
    m_window.global<UserState>().on_rotate([this](ERotation rotation) {
        m_controller.rotate(rotation_from_slint(rotation));
        refresh();
    });
    m_window.global<UserState>().on_flip_horizontal([this] { m_controller.flip_horizontal(); refresh(); });
    m_window.global<UserState>().on_flip_vertical([this] { m_controller.flip_vertical(); refresh(); });
    m_window.global<UserState>().on_cut_selection([this] {
        sync_colors();
        m_controller.cut_selection();
        refresh();
    });
    m_window.global<UserState>().on_copy_selection([this] {
        sync_colors();
        m_controller.refresh_transparent_color();
        m_controller.copy_selection();
        refresh();
    });
    m_window.global<UserState>().on_paste_selection([this] { do_paste(); });
    m_window.global<UserState>().on_check_clipboard([this] { check_clipboard(); });
    m_window.global<UserState>().on_transform_selection_content([this](EContentTransform transform) {
        sync_colors();
        m_controller.transform_selection_contents(transform_from_slint(transform));
        refresh();
    });

    m_window.global<UserState>().on_file_new([this] { do_file_new(); });
    m_window.global<UserState>().on_file_open([this] { do_file_open(); });
    m_window.global<UserState>().on_file_save([this] { (void)save_document(); });
    m_window.global<UserState>().on_file_save_as([this] { (void)save_document_as(); });
    m_window.global<UserState>().on_file_exit([this] { do_file_exit(); });
    m_window.global<UserState>().on_file_open_recent([this](int index) { open_recent(index); });
    m_window.global<UserState>().on_paste_from_file([this] { do_paste_from_file(); });

    m_window.global<UserState>().on_resize_dialog([this] { m_dialogs.open_resize(); });
    m_window.global<UserState>().on_edit_colors([this] { m_colors.open(); });
    m_window.global<UserState>().on_about([this] { m_dialogs.open_about(); });
    m_window.global<UserState>().on_settings([this] { m_dialogs.open_settings(); });
    m_window.global<UserState>().on_image_properties([this] { m_dialogs.open_image_properties(); });
    m_window.global<UserState>().on_floating_color_picked([this] { sync_colors(); });
    m_window.global<UserState>().on_floating_wheel_moved([this] { m_settings.save_floating_wheel(); });

    m_window.window().on_close_requested([this] {
        finish_shape();
        m_settings.save();
        if (!has_unsaved_work()) return slint::CloseRequestResponse::HideWindow;
        do_file_exit();
        return slint::CloseRequestResponse::KeepWindowShown;
    });

    refresh();
    m_settings.start();
    apply_zoom(m_window.global<UserState>().get_zoom());
    const std::weak_ptr<int> alive = m_lifetime;
    slint::invoke_from_event_loop([this, alive] {
        if (alive.expired()) return;
        const bool before = m_system_clipboard;
        check_clipboard();
        if (m_system_clipboard != before) refresh(ViewDirty::Document);
    });
    start_debug();
    if (m_controller.options().trace) {
        m_trace_timer.start(slint::TimerMode::Repeated, std::chrono::seconds(1), [this] { report_trace(); });
    }
}

UiState::~UiState() {
    if (m_canvas) m_canvas->shutdown();
}

void UiState::restore_settings() { m_settings.restore_window_geometry(); }

lsp_colors::EditColorsWindow& UiState::color_window() { return m_colors.window(); }
bool UiState::color_window_open() const noexcept { return m_colors.is_open(); }
lsp_confirm::ConfirmDialog& UiState::confirm_window() { return m_dialogs.confirm_window(); }
bool UiState::confirm_window_open() const noexcept { return m_dialogs.confirm_window_open(); }
lsp_message::MessageDialog& UiState::message_window() { return m_dialogs.message_window(); }
bool UiState::message_window_open() const noexcept { return m_dialogs.message_window_open(); }
lsp_resize::ResizeDialog& UiState::resize_window() { return m_dialogs.resize_window(); }
bool UiState::resize_window_open() const noexcept { return m_dialogs.resize_window_open(); }

bool UiState::live_stroke() const {
    if (!m_controller.input().active()) return false;
    const ToolId tool = tool_from_slint(m_window.global<UserState>().get_selected_tool());
    const std::optional<ToolDescriptor> desc = m_controller.tool_descriptor(tool);
    return desc && desc->runs_off_ui_thread;
}

void UiState::apply_zoom(float zoom) {
    const float prev_zoom = m_canvas->zoom();
    const float prev_ratio = m_canvas->device_ratio();
    m_canvas->apply_zoom(zoom);
    if (m_canvas->zoom() != prev_zoom || m_canvas->device_ratio() != prev_ratio) {
        m_selection_overlay.update_ants();
    }
}

void UiState::start_debug() {
    m_debug = m_controller.options().debug;
    if (!m_debug) return;
    m_window.global<DebugState>().set_enabled(true);
    m_debug_totals_at = DebugStats::Clock::now();
    m_lag_expected = m_debug_totals_at + kDebugLagTick;
    m_lag_timer.start(slint::TimerMode::Repeated, kDebugLagTick, [this] {
        const DebugStats::Clock::time_point now = DebugStats::Clock::now();
        if (now > m_lag_expected) m_debug_stats.loop_lag(now - m_lag_expected);
        m_lag_expected = now + kDebugLagTick;
    });
    m_debug_timer.start(slint::TimerMode::Repeated, kDebugPublishInterval, [this] { publish_debug(); });
    publish_debug();
}

void UiState::publish_debug() {
    const DebugStats::Clock::time_point now = DebugStats::Clock::now();
    std::string text = m_debug_stats.report(now);
    const double seconds = std::max(0.001, std::chrono::duration<double>(now - m_debug_totals_at).count());
    const Counters::Values totals = m_counters.total();
    Counters::Values delta{};
    for (std::size_t i = 0; i < delta.size(); ++i) delta[i] = totals[i] - m_debug_totals[i];
    m_debug_totals = totals;
    m_debug_totals_at = now;

    const UserState& user = m_window.global<UserState>();
    const DocumentState& document = m_window.global<DocumentState>();
    char line[200];
    std::snprintf(line, sizeof line, "updates  full %.0f/s  hover %.0f/s  recovered moves %.0f/s\n",
                  delta[Counters::Refresh] / seconds, delta[Counters::Hover] / seconds,
                  delta[Counters::Recovered] / seconds);
    text += line;
    std::snprintf(line, sizeof line, "upload   tile img %.0f/s  rows %.0f/s  overlay %.0f/s\n",
                  delta[Counters::TileImage] / seconds, delta[Counters::TileRow] / seconds,
                  delta[Counters::OverlayImage] / seconds);
    text += line;
    std::snprintf(line, sizeof line, "canvas   %dx%d  zoom %.2f  dpr %.2f\n", document.get_canvas_width(),
                  document.get_canvas_height(), static_cast<double>(user.get_zoom()),
                  static_cast<double>(m_canvas->device_ratio()));
    text += line;
    std::snprintf(line, sizeof line, "tiles    shown %zu  cache %.1f MB", m_canvas->shown_tile_count(),
                  static_cast<double>(m_canvas->cache_bytes()) / (1024.0 * 1024.0));
    text += line;
    m_window.global<DebugState>().set_text(slint::SharedString(text));
}

void UiState::report_trace() {
    if (!m_counters.periodic()) return;
    const Counters::Values counts = m_counters.take_periodic();
    LSP_LOG_DEBUG("refresh=%u hover=%u overlay_img=%u tile_img=%u tile_rows=%u image_from=%u",
                  counts[Counters::Refresh], counts[Counters::Hover], counts[Counters::OverlayImage],
                  counts[Counters::TileImage], counts[Counters::TileRow], counts[Counters::ImageFrom]);
}

void UiState::sync_colors() {
    const auto& state = m_window.global<UserState>();
    m_controller.colors() = {to_rgba(state.get_primary_color()), to_rgba(state.get_secondary_color())};
}

void UiState::sync_shape_style() {
    const auto& style = m_window.global<ShapeStyle>();
    ShapeOptions& options = m_controller.shape_options();
    options.kind = shape_from_slint(style.get_kind());
    options.outline = texture_from_slint(style.get_outline());
    options.fill = texture_from_slint(style.get_fill());
    options.thickness = style.get_thickness();
    options.opacity = std::clamp(m_window.global<ToolOptions>().get_brush_alpha(), 0.01f, 1.0f);
}

void UiState::sync_zoom() {
    m_controller.context().zoom = m_window.global<UserState>().get_zoom();
}

void UiState::do_restyle_shape() {
    const ShapeTool* shape = m_controller.shape_tool();
    if (shape == nullptr || !(shape->holds_shape() || shape->preview().visible)) return;
    sync_colors();
    sync_shape_style();
    m_controller.input().options_changed(ToolId::Shape);
    // A change can also paint the shape, which the whole view then has to show.
    refresh(shape->holds_shape()
                ? ViewDirty::ToolFrame | ViewDirty::ShapeOverlay | ViewDirty::Ants | ViewDirty::Hover
                : ViewDirty::All);
}

void UiState::refresh_hover() {
    const ScopedRefreshTimer timing(m_debug ? &m_debug_stats : nullptr);
    m_diagnostics.bump(Counters::Hover);
    m_move_pending = false;
    m_move_timer.stop();
    m_last_refresh = std::chrono::steady_clock::now();
    m_selection_overlay.update_hover();
}

void UiState::refresh_move() {
    const ViewDirty pending = m_view_sync.take_all();
    if (pending == ViewDirty::Hover) {
        refresh_hover();
        return;
    }
    refresh(pending);
}

void UiState::refresh_throttled(ViewDirty dirty) {
    m_view_sync.mark(dirty);
    const auto interval = std::chrono::milliseconds(m_controller.document().engine().info().input_coalesce_ms);
    const auto now = std::chrono::steady_clock::now();
    if (m_move_pending) return;
    if (now - m_last_refresh >= interval) {
        refresh_move();
        return;
    }
    m_move_pending = true;
    m_move_timer.start(slint::TimerMode::SingleShot,
        std::chrono::ceil<std::chrono::milliseconds>(interval - (now - m_last_refresh)), [this] {
        if (m_move_pending) refresh_move();
    });
}

void UiState::refresh(ViewDirty dirty) {
    dirty |= m_view_sync.take_all();
    if (dirty == ViewDirty::None) return;
    const ScopedRefreshTimer timing(m_debug ? &m_debug_stats : nullptr);
    m_diagnostics.bump(Counters::Refresh);
    m_move_pending = false;
    m_move_timer.stop();
    m_last_refresh = std::chrono::steady_clock::now();

    if (has_dirty(dirty, ViewDirty::Zoom)) {
        const ScopedPhase zooming(m_diagnostics, Phase::Zoom);
        const float prev_zoom = m_canvas->zoom();
        const float prev_ratio = m_canvas->device_ratio();
        m_canvas->apply_zoom(m_window.global<UserState>().get_zoom());
        if (m_canvas->zoom() != prev_zoom || m_canvas->device_ratio() != prev_ratio) {
            dirty |= ViewDirty::Ants | ViewDirty::Hover;
        }
    }

    const ToolId tool = tool_from_slint(m_window.global<UserState>().get_selected_tool());
    if (tool != m_last_tool) {
        if (m_last_tool == ToolId::Text && m_window.global<TextOverlay>().get_visible())
            m_text_overlay.commit_text(std::string(m_window.global<TextOverlay>().get_content()));
        m_controller.input().deactivate(m_last_tool);
        m_last_tool = tool;
        dirty |= ViewDirty::Canvas | ViewDirty::Document | ViewDirty::Title | ViewDirty::ToolFrame |
                 ViewDirty::ShapeOverlay | ViewDirty::TextOverlay | ViewDirty::Ants | ViewDirty::Hover;
    }

    CanvasDocument& document = m_controller.document();
    if (has_dirty(dirty, ViewDirty::Canvas)) {
        if (m_controller.transparent_selection()) {
            sync_colors();
            m_controller.refresh_transparent_color();
        }
        m_canvas->update();
    }

    if (has_dirty(dirty, ViewDirty::Document)) {
        auto& state = m_window.global<DocumentState>();
        const int width = document.width();
        const int height = document.height();
        const bool transparent = document.transparent_background();
        const SelectionMask& selection = document.selection();
        const RectI bounds = selection.bounds();
        const bool has_selection = selection.active() && !bounds.empty();
        const bool has_clipboard = !m_controller.clipboard().empty() || m_system_clipboard;

        if (!m_cached_doc.valid || m_cached_doc.canvas_width != width) {
            m_cached_doc.canvas_width = width;
            state.set_canvas_width(width);
        }
        if (!m_cached_doc.valid || m_cached_doc.canvas_height != height) {
            m_cached_doc.canvas_height = height;
            state.set_canvas_height(height);
        }
        if (!m_cached_doc.valid || m_cached_doc.transparent_background != transparent) {
            m_cached_doc.transparent_background = transparent;
            state.set_transparent_background(transparent);
        }
        if (!m_cached_doc.valid || m_cached_doc.has_selection != has_selection) {
            m_cached_doc.has_selection = has_selection;
            state.set_has_selection(has_selection);
        }
        if (!m_cached_doc.valid || m_cached_doc.has_clipboard != has_clipboard) {
            m_cached_doc.has_clipboard = has_clipboard;
            state.set_has_clipboard(has_clipboard);
        }
        if (!m_cached_doc.valid || m_cached_doc.selection_x != bounds.x) {
            m_cached_doc.selection_x = bounds.x;
            state.set_selection_x(bounds.x);
        }
        if (!m_cached_doc.valid || m_cached_doc.selection_y != bounds.y) {
            m_cached_doc.selection_y = bounds.y;
            state.set_selection_y(bounds.y);
        }
        if (!m_cached_doc.valid || m_cached_doc.selection_width != bounds.width) {
            m_cached_doc.selection_width = bounds.width;
            state.set_selection_width(bounds.width);
        }
        if (!m_cached_doc.valid || m_cached_doc.selection_height != bounds.height) {
            m_cached_doc.selection_height = bounds.height;
            state.set_selection_height(bounds.height);
        }
        m_cached_doc.valid = true;
    }

    if (has_dirty(dirty, ViewDirty::Hover)) m_selection_overlay.update_hover();

    if (has_dirty(dirty, ViewDirty::ToolFrame | ViewDirty::ShapeOverlay | ViewDirty::TextOverlay)) {
        const ScopedPhase previewing(m_diagnostics, Phase::Preview);
        if (has_dirty(dirty, ViewDirty::ToolFrame)) {
            m_controller.set_card_pictures(m_canvas->direct());
            sync_zoom();
            if (const ShapeTool* shape = m_controller.shape_tool(); shape != nullptr && shape->holds_shape()) {
                sync_colors();
                sync_shape_style();
            }
            m_controller.input().frame(m_last_tool);
        }
        if (has_dirty(dirty, ViewDirty::ShapeOverlay)) m_selection_overlay.update_shape_overlay();
        if (has_dirty(dirty, ViewDirty::TextOverlay)) m_text_overlay.update_overlay();
    }

    if (has_dirty(dirty, ViewDirty::Title)) {
        const ScopedPhase titling(m_diagnostics, Phase::Title);
        set_title();
    }
    if (has_dirty(dirty, ViewDirty::Ants)) m_selection_overlay.update_ants();
}

std::string UiState::document_name() const {
    return m_controller.has_current_path() ? m_controller.display_name() : m_messages.untitled();
}

PickerWords UiState::picker_words() const {
    return {m_messages.images(), m_messages.all_files(), m_messages.save_as()};
}

void UiState::set_title() {
    auto& state = m_window.global<DocumentState>();
    const std::string name = document_name();
    const bool modified = m_controller.history().is_modified();
    if (!m_cached_doc.title_valid || m_cached_doc.title != name) {
        m_cached_doc.title = name;
        state.set_title(slint::SharedString(name));
    }
    if (!m_cached_doc.title_valid || m_cached_doc.modified != modified) {
        m_cached_doc.modified = modified;
        state.set_modified(modified);
    }
    m_cached_doc.title_valid = true;
}

void UiState::after_document_change() {
    // Text still being typed belonged to the document that was replaced.
    m_text_overlay.cancel_text();
    m_window.global<UserState>().set_zoom(1.0f);
    sync_colors();
    refresh();
}

void UiState::run_pending() {
    const DialogsController::PendingAction action = m_dialogs.take_pending();
    if (action != DialogsController::PendingAction::None) finish_shape();
    switch (action) {
        case DialogsController::PendingAction::None: break;
        case DialogsController::PendingAction::New:
            (void)m_controller.new_document();
            after_document_change();
            break;
        case DialogsController::PendingAction::Open: open_document(); break;
        case DialogsController::PendingAction::OpenRecent: {
            const std::filesystem::path path = std::exchange(m_pending_path, {});
            if (!path.empty()) (void)open_path(path);
            break;
        }
        case DialogsController::PendingAction::Exit:
            m_settings.save();
            m_window.hide();
            break;
    }
}

void UiState::open_recent(int index) {
    const auto& recent = m_settings.recent_files();
    if (index < 0 || index >= static_cast<int>(recent.size())) return;
    m_pending_path = recent[static_cast<std::size_t>(index)];
    if (!std::filesystem::exists(m_pending_path)) {
        const std::filesystem::path missing = std::exchange(m_pending_path, {});
        m_settings.forget_recent_file(missing);
        m_dialogs.show_message(m_messages.open_failed(), m_messages.file_not_found(utf8_from_path(missing)));
        return;
    }
    finish_shape();
    if (has_unsaved_work()) {
        m_dialogs.ask_unsaved(DialogsController::PendingAction::OpenRecent);
        return;
    }
    m_dialogs.set_pending(DialogsController::PendingAction::OpenRecent);
    run_pending();
}

bool UiState::open_startup_file(const std::filesystem::path& path) {
    std::error_code error;
    const std::filesystem::path full = std::filesystem::absolute(path, error);
    if (!std::filesystem::is_regular_file(full, error)) {
        LSP_LOG_WARN("\"%s\" is not a file, starting with a blank canvas",
                     utf8_from_path(full).c_str());
        start_blank_canvas();
        return false;
    }
    if (open_path(full)) return true;
    LSP_LOG_WARN("\"%s\" could not be opened, starting with a blank canvas",
                 utf8_from_path(full).c_str());
    start_blank_canvas();
    return false;
}

void UiState::start_blank_canvas() {
    (void)m_controller.new_document();
    after_document_change();
}

bool UiState::open_path(const std::filesystem::path& path) {
    if (const IoResult result = m_controller.open_document(path); !result.ok) {
        m_dialogs.show_message(m_messages.open_failed(), m_messages.localized(result.error));
        return false;
    }
    after_document_change();
    m_settings.note_recent_file(path);
    return true;
}

void UiState::do_file_new() {
    finish_shape();
    if (has_unsaved_work()) {
        m_dialogs.ask_unsaved(DialogsController::PendingAction::New);
        return;
    }
    m_dialogs.set_pending(DialogsController::PendingAction::New);
    run_pending();
}

void UiState::do_file_open() {
    finish_shape();
    if (has_unsaved_work()) {
        m_dialogs.ask_unsaved(DialogsController::PendingAction::Open);
        return;
    }
    open_document();
}

bool UiState::save_document() {
    finish_shape();
    if (!m_controller.can_save_in_place()) return save_document_as();
    if (const IoResult result = m_controller.save_document(); !result.ok) {
        m_dialogs.show_message(m_messages.save_failed(), m_messages.localized(result.error));
        return false;
    }
    set_title();
    m_settings.note_recent_file(m_controller.current_path());
    return true;
}

bool UiState::save_document_as() {
    finish_shape();
    if (!ensure_file_dialogs()) return false;
    const std::string stem = m_controller.has_current_path() ? utf8_from_path(m_controller.current_path().stem())
                                                              : m_messages.untitled();
    const std::optional<std::filesystem::path> chosen = pick_image_to_save(
        m_settings.dialog_directory(m_controller.default_directory()),
        stem + std::string(m_controller.codecs().default_writer().extensions().front()), m_controller.codecs(),
        picker_words());
    if (!chosen) return false;

    std::filesystem::path path = *chosen;
    const Codec* codec = m_controller.codecs().writer_for_path(path);
    if (codec == nullptr) {
        codec = &m_controller.codecs().default_writer();
        path += std::string(codec->extensions().front());
    }
    if (const IoResult result = m_controller.save_document(path, *codec); !result.ok) {
        m_dialogs.show_message(m_messages.save_failed(), m_messages.localized(result.error));
        return false;
    }
    set_title();
    m_settings.note_recent_file(path);
    return true;
}

void UiState::open_document() {
    if (!ensure_file_dialogs()) return;
    const std::optional<std::filesystem::path> path =
        pick_image_to_open(m_messages.open(), m_settings.dialog_directory(m_controller.default_directory()),
                           m_controller.codecs(), picker_words());
    if (!path) return;
    (void)open_path(*path);
}

bool UiState::ensure_file_dialogs() {
    if (file_dialogs_available()) return true;
    m_dialogs.show_message(m_messages.no_file_dialog(), m_messages.no_file_dialog_text());
    return false;
}

void UiState::do_file_exit() {
    finish_shape();
    if (has_unsaved_work()) {
        m_dialogs.ask_unsaved(DialogsController::PendingAction::Exit);
        return;
    }
    m_settings.save();
    m_window.hide();
}

void UiState::check_clipboard() { m_system_clipboard = Clipboard::has_image(); }

void UiState::finish_shape() {
    m_controller.input().deactivate(ToolId::Shape);
    refresh();
}

void UiState::commit_open_text() {
    if (m_text_overlay.text_open())
        m_text_overlay.commit_text(std::string(m_window.global<TextOverlay>().get_content()));
}

bool UiState::has_unsaved_work() const {
    if (m_controller.history().is_modified()) return true;
    return m_text_overlay.text_open() && !m_window.global<TextOverlay>().get_content().empty();
}

void UiState::do_paste() {
    std::string error;
    std::optional<PixelBuffer> held = m_controller.read_system_clipboard(&error);
    const bool copied_here = held.has_value() && m_controller.is_own_copy(*held);
    const bool from_here = !held.has_value() || copied_here;
    if (from_here && m_controller.clipboard().empty()) {
        if (!error.empty())
            m_dialogs.show_message(m_messages.paste_failed(), m_messages.localized(error));
        else
            LSP_LOG_WARN("Paste failed: the clipboard does not contain an image");
        return;
    }
    commit_open_text();
    finish_shape();
    if (from_here) {
        m_controller.paste_clipboard();
    } else if (const IoResult result = m_controller.paste_image(std::move(*held)); !result.ok) {
        m_dialogs.show_message(m_messages.paste_failed(), m_messages.localized(result.error));
        return;
    }
    m_system_clipboard = true;
    m_window.global<UserState>().set_selected_tool(ETool::SELECTION);
    refresh();
}

void UiState::do_paste_from_file() {
    if (!ensure_file_dialogs()) return;
    const std::optional<std::filesystem::path> path =
        pick_image_to_open(m_messages.paste_from_file(),
                           m_settings.dialog_directory(m_controller.default_directory()), m_controller.codecs(),
                           picker_words());
    if (!path) return;
    commit_open_text();
    finish_shape();
    if (const IoResult result = m_controller.paste_from_file(*path); !result.ok) {
        m_dialogs.show_message(m_messages.paste_failed(), m_messages.localized(result.error));
        return;
    }
    m_window.global<UserState>().set_selected_tool(ETool::SELECTION);
    refresh();
}

}  // namespace lsp
