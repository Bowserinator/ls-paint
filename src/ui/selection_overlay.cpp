#include "ui/selection_overlay.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <string>
#include <utility>

#include "core/document_source.hpp"
#include "render/slint_bridge.hpp"
#include "drawing/selection/selection_ops.hpp"
#include "drawing/tools/selection_handles.hpp"
#include "drawing/tools/selection_tool.hpp"
#include "drawing/tools/text_tool.hpp"
#include "ui/cursor_overlay.hpp"
#include "ui/cursor_types.hpp"
#include "ui/slint_converters.hpp"
#include "core/color.hpp"
#include "util/math.hpp"
#include "util/strings.hpp"

namespace lsp {

namespace {

constexpr int kAntSegment = 3;
constexpr auto kAntTick = std::chrono::milliseconds(80);
constexpr float kAntClipLength = 4096.0f;
constexpr int kAntClipMargin = 128;

constexpr slint::Rgba8Pixel kAntDarkPixel{0x00, 0x63, 0xe5, 0xff};
constexpr slint::Rgba8Pixel kAntLightPixel{0xff, 0xff, 0xff, 0xff};

void append_ant_runs(const std::vector<Point2f>& outline, bool closed, int phase, int segment, const RectI* clip,
                     std::vector<SelectionDash>& dark, std::vector<SelectionDash>& light) {
    if (outline.empty()) return;
    const int period = segment * 2;

    struct Run {
        int x = 0;
        int y = 0;
        int w = 0;
        int h = 0;
        bool dark = false;
        bool open = false;
    } run;
    auto flush = [&] {
        if (!run.open) return;
        (run.dark ? dark : light)
            .push_back({static_cast<float>(run.x), static_cast<float>(run.y),
                        static_cast<float>(run.w), static_cast<float>(run.h)});
        run.open = false;
    };

    int step = 0;
    int last_x = 0;
    int last_y = 0;
    bool have_last = false;
    auto add_cell = [&](int x, int y) {
        if (have_last && x == last_x && y == last_y) return;
        last_x = x;
        last_y = y;
        have_last = true;
        const int offset = (((step++ - phase) % period) + period) % period;
        if (clip != nullptr && !clip->contains(x, y)) {
            flush();
            return;
        }
        const bool is_dark = offset < segment;
        if (run.open && run.dark == is_dark) {
            if (run.h == 1 && y == run.y && x == run.x + run.w) {
                ++run.w;
                return;
            }
            if (run.w == 1 && x == run.x && y == run.y + run.h) {
                ++run.h;
                return;
            }
        }
        flush();
        run = {x, y, 1, 1, is_dark, true};
    };

    auto skip = [&](int cells) {
        flush();
        step += cells;
        have_last = false;
    };

    const std::size_t count = outline.size();
    const std::size_t segments = closed ? count : count - 1;
    for (std::size_t i = 0; i < segments; ++i) {
        const Point2f& from = outline[i];
        const Point2f& to = outline[(i + 1) % count];
        const int x0 = round_to_int(from.x);
        const int y0 = round_to_int(from.y);
        const int x1 = round_to_int(to.x);
        const int y1 = round_to_int(to.y);
        const int steps = std::max(std::abs(x1 - x0), std::abs(y1 - y0));
        if (clip != nullptr && steps > 0 && (x0 == x1 || y0 == y1)) {
            const bool horizontal = y0 == y1;
            const int along = horizontal ? x0 : y0;
            const int across = horizontal ? y0 : x0;
            const int sign = (horizontal ? x1 > x0 : y1 > y0) ? 1 : -1;
            const int near_edge = horizontal ? clip->x : clip->y;
            const int far_edge = horizontal ? clip->right() : clip->bottom();
            const int lane_low = horizontal ? clip->y : clip->x;
            const int lane_high = horizontal ? clip->bottom() : clip->right();
            int first = 0;
            int last = 0;
            if (across >= lane_low && across < lane_high) {
                first = sign > 0 ? near_edge - along : along - (far_edge - 1);
                last = sign > 0 ? far_edge - along : along - near_edge + 1;
                first = std::clamp(first, 0, steps);
                last = std::clamp(last, first, steps);
            }
            skip(first);
            for (int k = first; k < last; ++k) {
                add_cell(horizontal ? x0 + sign * k : x0, horizontal ? y0 : y0 + sign * k);
            }
            skip(steps - last);
        } else {
            for (int k = 0; k < steps; ++k) {
                add_cell(x0 + (x1 - x0) * k / steps, y0 + (y1 - y0) * k / steps);
            }
        }
        if (steps == 0 || (!closed && i + 1 == segments)) add_cell(x1, y1);
    }
    flush();
}

RectI border_box(const RectI& bounds, float scale) {
    const int left = round_to_int(bounds.x * scale);
    const int top = round_to_int(bounds.y * scale);
    const int right = std::max(left, round_to_int(bounds.right() * scale) - 1);
    const int bottom = std::max(top, round_to_int(bounds.bottom() * scale) - 1);
    return {left, top, right - left + 1, bottom - top + 1};
}

std::vector<Point2f> border_outline(const RectI& bounds, float scale) {
    const RectI box = border_box(bounds, scale);
    const float left = static_cast<float>(box.x);
    const float top = static_cast<float>(box.y);
    const float right = static_cast<float>(box.right() - 1);
    const float bottom = static_cast<float>(box.bottom() - 1);
    return {{left, top}, {right, top}, {right, bottom}, {left, bottom}};
}

std::vector<Point2f> scaled(const std::vector<Point2f>& points, float scale) {
    std::vector<Point2f> result;
    result.reserve(points.size());
    for (const Point2f& point : points) result.push_back({point.x * scale, point.y * scale});
    return result;
}

std::vector<SelectionGrip> grip_centres(const RectI& bounds, float scale) {
    const RectI box = border_box(bounds, scale);
    std::vector<SelectionGrip> grips;
    for (const SelectionHandle handle : kSelectionHandles) {
        const Point2f anchor = handle_anchor(box, handle);
        grips.push_back({anchor.x + 0.5f, anchor.y + 0.5f});
    }
    return grips;
}

std::vector<Point2f> turned_frame(const RectI& frame, float rotation, float scale) {
    std::vector<Point2f> points;
    for (const SelectionHandle handle : {SelectionHandle::Nw, SelectionHandle::Ne, SelectionHandle::Se,
                                         SelectionHandle::Sw}) {
        const Point2f corner = shape::turned_about_middle(frame, handle_anchor(frame, handle), rotation);
        points.push_back({(corner.x + 0.5f) * scale, (corner.y + 0.5f) * scale});
    }
    points.push_back(points.front());
    return points;
}

std::vector<SelectionGrip> shape_grip_centres(const ShapePreview& shape, float scale) {
    std::vector<SelectionGrip> grips;
    if (shape.frame && shape.frame->width >= kMinHandleSpan && shape.frame->height >= kMinHandleSpan) {
        if (shape.rotation == 0.0f) {
            grips = grip_centres(*shape.frame, scale);
        } else {
            for (const SelectionHandle handle : kSelectionHandles) {
                const Point2f anchor = shape::turned_about_middle(
                    *shape.frame, handle_anchor(*shape.frame, handle), shape.rotation);
                grips.push_back({(anchor.x + 0.5f) * scale, (anchor.y + 0.5f) * scale});
            }
        }
    }
    for (const Point2f& point : shape.points)
        grips.push_back({(point.x + 0.5f) * scale, (point.y + 0.5f) * scale});
    return grips;
}

std::vector<Point2f> turned_corners(const FloatingContents& contents) {
    const RectI box = contents.turn_bounds;
    const float centre_x = box.x + box.width / 2.0f;
    const float centre_y = box.y + box.height / 2.0f;
    const auto [straight, square] = turn_by(radians_from_degrees(contents.rotation));
    const float left = static_cast<float>(box.x);
    const float top = static_cast<float>(box.y);
    const float right = static_cast<float>(box.x + box.width);
    const float bottom = static_cast<float>(box.y + box.height);
    const float corners[4][2] = {{left, top}, {right, top}, {right, bottom}, {left, bottom}};
    std::vector<Point2f> points;
    points.reserve(5);
    for (const auto& corner : corners) {
        const float dx = corner[0] - centre_x;
        const float dy = corner[1] - centre_y;
        points.push_back(
            {centre_x + dx * straight - dy * square, centre_y + dx * square + dy * straight});
    }
    points.push_back(points.front());
    return points;
}

slint::Image ant_edge_frame(bool horizontal, int length, int first_step, int sign, int phase) {
    const int period = kAntSegment * 2;
    const auto count = static_cast<std::uint32_t>(length);
    slint::SharedPixelBuffer<slint::Rgba8Pixel> pixels(horizontal ? count : 1U, horizontal ? 1U : count);
    slint::Rgba8Pixel* out = pixels.begin();
    for (int i = 0; i < length; ++i) {
        const int offset = (((first_step + sign * i - phase) % period) + period) % period;
        out[i] = offset < kAntSegment ? kAntDarkPixel : kAntLightPixel;
    }
    return slint::Image(std::move(pixels));
}

}  // namespace

SelectionOverlayController::SelectionOverlayController(AppWindow& window, AppController& controller,
                                                       CanvasPresenter& canvas, Diagnostics diagnostics,
                                                       std::function<bool()> is_live_stroke)
    : m_window(window),
      m_controller(controller),
      m_canvas(canvas),
      m_diagnostics(diagnostics),
      m_is_live_stroke(std::move(is_live_stroke)) {
    m_shape_patches = std::make_shared<slint::VectorModel<StrokePatch>>();
    m_window.global<ShapeOverlay>().set_patches(m_shape_patches);
    m_ant_edge_model = std::make_shared<slint::VectorModel<SelectionEdge>>();
    m_window.global<DocumentState>().set_ants_edges(m_ant_edge_model);
}

void SelectionOverlayController::sync_ants_timer(bool needed) {
    if (needed == m_ants_timer.running()) return;
    if (needed) {
        m_ants_timer.start(slint::TimerMode::Repeated, kAntTick, [this] { advance_ant_phase(); });
    } else {
        m_ants_timer.stop();
    }
}

void SelectionOverlayController::advance_ant_phase() {
    if (!m_ants_visible) {
        sync_ants_timer(false);
        return;
    }
    m_ant_phase = (m_ant_phase + 1) % kAntPhasePeriod;
    if (m_ants_edges_shown) {
        publish_ant_edges_phase();
    } else if (m_ants_dashes_shown) {
        publish_ant_dashes_phase();
    }
}

void SelectionOverlayController::update_hover() {
    const ScopedPhase cursor(m_diagnostics, Phase::Cursor);
    publish_hover_color();
    publish_cursor_overlay();
}

void SelectionOverlayController::publish_hover_color() {
    auto& state = m_window.global<UserState>();
    const CanvasDocument& document = m_controller.document();
    const int x = floor_to_int(state.get_cursor_x());
    const int y = floor_to_int(state.get_cursor_y());
    if (!state.get_cursor_on_canvas() || !document.bounds().contains(x, y)) {
        if (m_hover_valid) state.set_hover_color_text(slint::SharedString());
        m_hover_valid = false;
        return;
    }
    if (m_hover_valid && m_is_live_stroke && m_is_live_stroke()) return;
    const std::uint64_t serial = m_canvas.paper_serial();
    if (m_hover_valid && x == m_hover_x && y == m_hover_y && m_hover_serial == serial) return;
    m_hover_valid = true;
    m_hover_x = x;
    m_hover_y = y;
    m_hover_serial = serial;

    const Rgba8 pixel = document.display_region({x, y, 1, 1}).at(0, 0);
    state.set_hover_color_text(
        slint::SharedString("(" + std::to_string(pixel.r) + "," + std::to_string(pixel.g) + "," +
                            std::to_string(pixel.b) + ") " + uppered(to_hex(pixel))));
}

void SelectionOverlayController::publish_cursor_overlay() {
    auto& state = m_window.global<UserState>();
    if (!state.get_cursor_on_canvas()) {
        if (m_overlay_reach != 0) {
            state.set_cursor_overlay(slint::Image());
            state.set_cursor_overlay_reach(0.0F);
        }
        m_overlay_reach = 0;
        m_overlay_pixels = PixelBuffer();
        return;
    }

    const auto& options = m_window.global<ToolOptions>();
    const ETool tool = state.get_selected_tool();
    const bool brush_tool =
        tool == ETool::BRUSH || tool == ETool::PENCIL || tool == ETool::ERASER;
    const EBrushKind kind = tool == ETool::BRUSH ? options.get_brush_kind() : EBrushKind::BRUSH;
    const float zoom = state.get_zoom() * m_canvas.device_ratio();
    const int size = std::max(1, round_to_int(options.get_brush_size()));
    const float length = static_cast<float>(size) * zoom;
    const float tip_x = size % 2 == 1 ? std::floor(state.get_cursor_x()) + 0.5F
                                      : std::round(state.get_cursor_x());
    const float tip_y = size % 2 == 1 ? std::floor(state.get_cursor_y()) + 0.5F
                                      : std::round(state.get_cursor_y());
    const bool nib = kind == EBrushKind::CALLIGRAPHY1 || kind == EBrushKind::CALLIGRAPHY2;

    CursorShape shape;
    shape.pointer = {state.get_cursor_x(), state.get_cursor_y()};
    shape.zoom = zoom;
    shape.tip.shown = brush_tool;
    shape.tip.square =
        kind == EBrushKind::MARKER || (kind == EBrushKind::BRUSH && options.get_brush_square());
    shape.tip.half_width = length / 2.0F;
    shape.tip.half_height = (nib ? std::max(2.0F, length * 0.3F) : length) / 2.0F;
    shape.tip.offset_x = (tip_x - shape.pointer.x) * zoom;
    shape.tip.offset_y = (tip_y - shape.pointer.y) * zoom;
    shape.tip.rotation_degrees = kind == EBrushKind::CALLIGRAPHY1   ? 45.0F
                                 : kind == EBrushKind::CALLIGRAPHY2 ? -45.0F
                                                                    : 0.0F;
    shape.crosshair = !brush_tool || length < 16.0F;

    const CursorOverlay overlay =
        render_cursor_overlay(DocumentSource(m_controller.document()), shape, kCanvasViewColor);
    if (overlay.reach == m_overlay_reach && (overlay.reach == 0 || overlay.pixels == m_overlay_pixels)) return;
    m_overlay_reach = overlay.reach;
    m_overlay_pixels = overlay.pixels;
    m_diagnostics.bump(Counters::OverlayImage);
    state.set_cursor_overlay(overlay.reach > 0 ? image_from(overlay.pixels, m_diagnostics) : slint::Image());
    state.set_cursor_overlay_reach(static_cast<float>(overlay.reach));
}

void SelectionOverlayController::update_shape_overlay() {
    const ShapeTool* shape_tool = m_controller.shape_tool();
    if (shape_tool == nullptr) return;
    const ShapePreview& preview = shape_tool->preview();
    auto& shape_overlay = m_window.global<ShapeOverlay>();
    shape_overlay.set_visible(preview.visible);
    shape_overlay.set_opacity(preview.opacity);
    if (!preview.visible) {
        m_shape_preview_revision = 0;
        if (m_shape_patches->row_count() > 0) m_shape_patches->clear();
        if (m_shape_art_shown) shape_overlay.set_art(slint::Image());
        m_shape_art_shown = false;
        return;
    }
    if (preview.revision == m_shape_preview_revision) return;
    m_shape_preview_revision = preview.revision;
    if (preview.on_card && m_canvas.direct()) {
        if (m_shape_patches->row_count() > 0) m_shape_patches->clear();
        shape_overlay.set_art_x(static_cast<float>(preview.region.x));
        shape_overlay.set_art_y(static_cast<float>(preview.region.y));
        m_shape_art_shown = true;
        m_canvas.request_art();
        return;
    }
    if (m_shape_art_shown) shape_overlay.set_art(slint::Image());
    m_shape_art_shown = false;
    std::vector<StrokePatch> patches;
    patches.reserve(preview.tiles.size());
    for (const RectI& tile : preview.tiles) {
        const RectI local{tile.x - preview.region.x, tile.y - preview.region.y, tile.width, tile.height};
        patches.push_back(StrokePatch{image_from(preview.pixels, local, m_diagnostics), static_cast<float>(tile.x),
                                      static_cast<float>(tile.y)});
    }
    m_shape_patches->set_vector(std::move(patches));
}

void SelectionOverlayController::publish_grips(std::vector<SelectionGrip> grips) {
    if (m_grips && m_grips->row_count() == grips.size()) {
        for (std::size_t i = 0; i < grips.size(); ++i) {
            if (!(m_grips->row_data(i) == grips[i])) m_grips->set_row_data(i, grips[i]);
        }
        return;
    }
    m_grips = std::make_shared<slint::VectorModel<SelectionGrip>>(std::move(grips));
    m_window.global<DocumentState>().set_grips(m_grips);
}

void SelectionOverlayController::clear_ant_dashes() {
    if (!m_ants_dashes_shown && m_ants_key.empty()) return;
    const bool was_shown = m_ants_dashes_shown;
    m_ants_dashes_shown = false;
    m_ant_dashes_phase = -1;
    m_ant_dash_frames = {};
    m_ant_outlines.clear();
    m_ant_clip.reset();
    m_ants_key.clear();
    if (!was_shown) return;
    auto& state = m_window.global<DocumentState>();
    state.set_ants_dark(std::make_shared<slint::VectorModel<SelectionDash>>(std::vector<SelectionDash>{}));
    state.set_ants_light(std::make_shared<slint::VectorModel<SelectionDash>>(std::vector<SelectionDash>{}));
}

void SelectionOverlayController::clear_ant_edges() {
    m_ants_edges_shown = false;
    m_ant_edges.clear();
    m_ant_edges_key.clear();
    m_ant_edges_phase = -1;
    if (m_ant_edge_model->row_count() == 0) return;
    m_ant_edge_model = std::make_shared<slint::VectorModel<SelectionEdge>>();
    m_window.global<DocumentState>().set_ants_edges(m_ant_edge_model);
}

void SelectionOverlayController::publish_ant_edges(const RectI& box, const std::optional<RectI>& clip) {
    std::vector<int> key{box.x, box.y, box.width, box.height};
    if (clip) key.insert(key.end(), {clip->x, clip->y, clip->width, clip->height});
    if (key != m_ant_edges_key) {
        m_ant_edges_key = std::move(key);
        m_ant_edges.clear();
        const int left = box.x;
        const int top = box.y;
        const int right = box.right() - 1;
        const int bottom = box.bottom() - 1;
        const int across = right - left;
        const int down = bottom - top;
        const auto add = [&](bool horizontal, int lane, int start, int count, int base, int sign) {
            int low = start;
            int high = start + count;
            if (clip) {
                const int lane_low = horizontal ? clip->y : clip->x;
                const int lane_high = horizontal ? clip->bottom() : clip->right();
                if (lane < lane_low || lane >= lane_high) return;
                low = std::max(low, horizontal ? clip->x : clip->y);
                high = std::min(high, horizontal ? clip->right() : clip->bottom());
            }
            if (high <= low) return;
            AntEdge edge;
            edge.horizontal = horizontal;
            edge.x = horizontal ? low : lane;
            edge.y = horizontal ? lane : low;
            edge.length = high - low;
            edge.first_step = base + sign * (low - start);
            edge.sign = sign;
            m_ant_edges.push_back(std::move(edge));
        };
        add(true, top, left, across, 0, 1);
        add(false, right, top, down, across, 1);
        add(true, bottom, left + 1, across, 2 * across + down - 1, -1);
        add(false, left, top + 1, down, 2 * across + 2 * down - 1, -1);
        m_ant_edges_phase = -1;
    }

    m_ants_edges_shown = true;
    publish_ant_edges_phase();
}

void SelectionOverlayController::publish_ant_edges_phase() {
    const int phase = m_ant_phase % kAntPhasePeriod;
    if (phase == m_ant_edges_phase) return;
    m_ant_edges_phase = phase;

    std::vector<SelectionEdge> rows;
    rows.reserve(m_ant_edges.size());
    for (AntEdge& edge : m_ant_edges) {
        std::optional<slint::Image>& frame = edge.frames[static_cast<std::size_t>(phase)];
        if (!frame) frame = ant_edge_frame(edge.horizontal, edge.length, edge.first_step, edge.sign, phase);
        const float length = static_cast<float>(edge.length);
        rows.push_back({*frame, static_cast<float>(edge.x), static_cast<float>(edge.y),
                        edge.horizontal ? length : 1.0f, edge.horizontal ? 1.0f : length});
    }
    if (m_ant_edge_model->row_count() == rows.size()) {
        for (std::size_t i = 0; i < rows.size(); ++i) m_ant_edge_model->set_row_data(i, rows[i]);
        return;
    }
    m_ant_edge_model = std::make_shared<slint::VectorModel<SelectionEdge>>(std::move(rows));
    m_window.global<DocumentState>().set_ants_edges(m_ant_edge_model);
}

void SelectionOverlayController::publish_ant_dashes_phase() {
    const int phase = m_ant_phase % kAntPhasePeriod;
    if (m_ants_dashes_shown && phase == m_ant_dashes_phase) return;
    AntDashFrame& frame = m_ant_dash_frames[static_cast<std::size_t>(phase)];
    if (!frame.dark) {
        std::vector<SelectionDash> dark;
        std::vector<SelectionDash> light;
        for (const AntOutline& outline : m_ant_outlines) {
            append_ant_runs(outline.points, outline.closed, phase, kAntSegment,
                            m_ant_clip ? &*m_ant_clip : nullptr, dark, light);
        }
        frame.dark = std::make_shared<slint::VectorModel<SelectionDash>>(std::move(dark));
        frame.light = std::make_shared<slint::VectorModel<SelectionDash>>(std::move(light));
    }
    auto& state = m_window.global<DocumentState>();
    state.set_ants_dark(frame.dark);
    state.set_ants_light(frame.light);
    m_ant_dashes_phase = phase;
    m_ants_dashes_shown = true;
}

void SelectionOverlayController::update_ants() {
    const ScopedPhase timing(m_diagnostics, Phase::Ants);
    const CanvasDocument& document = m_controller.document();
    const SelectionMask& selection = document.selection();
    const RectI bounds = selection.bounds();
    const bool visible = selection.active() && !bounds.empty();

    const SelectionTool* selection_tool = m_controller.selection_tool();
    const std::vector<Point2f>* preview_points =
        selection_tool != nullptr ? &selection_tool->preview_points() : nullptr;
    const bool lassoing = preview_points != nullptr && preview_points->size() >= 2;

    const ETool tool = m_window.global<UserState>().get_selected_tool();
    const TextTool* text_tool = m_controller.text_tool();
    const TextOverlayState text = text_tool != nullptr ? text_tool->overlay() : TextOverlayState{};
    const bool text_gripped = text.visible && tool == ETool::TEXT;

    const ShapeTool* shape_tool = m_controller.shape_tool();
    const ShapePreview shape = shape_tool != nullptr ? shape_tool->preview() : ShapePreview{};
    const bool shape_gripped = shape.visible && tool == ETool::SHAPE && (shape.frame || !shape.points.empty());

    const bool framed = shape_gripped && shape.frame.has_value();
    const bool drawing = lassoing || framed;
    const bool show_ants = visible || drawing;
    const bool gripping = (visible && tool == ETool::SELECTION) || text_gripped || shape_gripped;

    if (gripping || m_move_hover || m_move_active || m_rotate_hover || m_rotate_active) {
        const ToolInteraction interaction = m_controller.tool_interaction(tool_from_slint(tool));
        auto& resize_state = m_window.global<ResizeOverlay>();
        const EResizeCursor resize_cursor =
            gripping ? resize_cursor_to_slint(resize_cursor_for(interaction.resize_handle)) : EResizeCursor::NONE;
        if (resize_state.get_cursor() != resize_cursor) resize_state.set_cursor(resize_cursor);

        if (interaction.move_hover != m_move_hover || interaction.move_dragging != m_move_active) {
            m_move_hover = interaction.move_hover;
            m_move_active = interaction.move_dragging;
            auto& overlay = m_window.global<MoveOverlay>();
            overlay.set_hover(interaction.move_hover);
            overlay.set_dragging(interaction.move_dragging);
        }

        if (interaction.rotate_hover != m_rotate_hover || interaction.rotate_active != m_rotate_active) {
            m_rotate_hover = interaction.rotate_hover;
            m_rotate_active = interaction.rotate_active;
            auto& zone = m_window.global<RotateOverlay>();
            zone.set_hover(interaction.rotate_hover);
            zone.set_rotating(interaction.rotate_active);
        }
        auto& zone = m_window.global<RotateOverlay>();
        if (zone.get_centre_x() != interaction.rotate_centre.x) zone.set_centre_x(interaction.rotate_centre.x);
        if (zone.get_centre_y() != interaction.rotate_centre.y) zone.set_centre_y(interaction.rotate_centre.y);
    } else {
        auto& resize_state = m_window.global<ResizeOverlay>();
        if (resize_state.get_cursor() != EResizeCursor::NONE) resize_state.set_cursor(EResizeCursor::NONE);
    }

    sync_ants_timer(show_ants);

    const float ratio = m_canvas.device_ratio();
    const float scale = m_window.global<UserState>().get_zoom() * ratio;
    const bool dragging = m_controller.input().active();
    const RectI text_box = text_gripped ? text_box_bounds(text) : RectI{};

    if (!show_ants && !shape_gripped) {
        if (m_ants_input.valid || m_ants_visible || m_ants_edges_shown || m_ants_dashes_shown) {
            m_ants_visible = false;
            m_ants_clip_eligible = false;
            m_ants_input = {};
            clear_ant_dashes();
            clear_ant_edges();
            m_text_grips_key = {-1.0f};
        }
        std::vector<SelectionGrip> text_grips;
        std::vector<float> text_grips_key;
        if (text_gripped && (dragging || (text_box.width >= kMinHandleSpan && text_box.height >= kMinHandleSpan))) {
            text_grips = grip_centres(text_box, scale);
            text_grips_key = {static_cast<float>(text_box.x), static_cast<float>(text_box.y),
                              static_cast<float>(text_box.width), static_cast<float>(text_box.height), scale};
        }
        if (text_grips_key != m_text_grips_key) {
            m_text_grips_key = std::move(text_grips_key);
            publish_grips(std::move(text_grips));
        }
        return;
    }

    const std::optional<FloatingContents>& floating = document.floating();
    AntsInputKey input_key;
    input_key.valid = true;
    input_key.visible = visible;
    input_key.drawing = drawing;
    input_key.shape_gripped = shape_gripped;
    input_key.text_gripped = text_gripped;
    input_key.dragging = dragging;
    input_key.selection_revision = visible ? selection.revision() : 0;
    input_key.bounds = visible ? bounds : RectI{};
    input_key.has_floating = visible && floating.has_value();
    if (input_key.has_floating) {
        input_key.floating_rotation = floating->rotation;
        input_key.turn_bounds = floating->turn_bounds;
    }
    input_key.lassoing = lassoing;
    if (lassoing) {
        input_key.lasso_count = preview_points->size();
        input_key.lasso_last_x = preview_points->back().x;
        input_key.lasso_last_y = preview_points->back().y;
    }
    input_key.tool = tool;
    input_key.text_box = text_box;
    input_key.shape_revision = shape_gripped ? shape.revision : 0;
    input_key.shape_framed = framed;
    input_key.shape_frame = framed ? *shape.frame : RectI{};
    input_key.shape_rotation = shape_gripped ? shape.rotation : 0.0f;
    input_key.shape_points = shape_gripped ? shape.points.size() : 0;
    input_key.scale = scale;

    const ViewArea view = m_window.get_view_area();
    if (m_ants_clip_eligible) {
        input_key.view_x = view.x;
        input_key.view_y = view.y;
        input_key.view_w = view.width;
        input_key.view_h = view.height;
    }
    if (input_key == m_ants_input) return;

    std::vector<AntOutline> outlines;
    bool upright = false;
    if (visible) {
        if (floating.has_value() && floating->rotation != 0.0f) {
            outlines.push_back({scaled(turned_corners(*floating), scale), false});
        } else {
            outlines.push_back({border_outline(bounds, scale), true});
            upright = true;
        }
    }
    if (framed && shape.rotation != 0.0f)
        outlines.push_back({turned_frame(*shape.frame, shape.rotation, scale), false});
    else if (framed)
        outlines.push_back({border_outline(*shape.frame, scale), true});
    if (lassoing) outlines.push_back({scaled(*preview_points, scale), false});

    float length = 0.0f;
    for (const AntOutline& outline : outlines) {
        for (std::size_t i = 1; i < outline.points.size(); ++i)
            length += std::abs(outline.points[i].x - outline.points[i - 1].x) +
                      std::abs(outline.points[i].y - outline.points[i - 1].y);
    }
    m_ants_clip_eligible = length > kAntClipLength;
    if (m_ants_clip_eligible) {
        input_key.view_x = view.x;
        input_key.view_y = view.y;
        input_key.view_w = view.width;
        input_key.view_h = view.height;
    } else {
        input_key.view_x = 0.0f;
        input_key.view_y = 0.0f;
        input_key.view_w = 0.0f;
        input_key.view_h = 0.0f;
    }
    m_ants_input = input_key;

    std::optional<RectI> clip;
    if (m_ants_clip_eligible && view.width > 0.0f && view.height > 0.0f) {
        const int left = floor_to_int(view.x * scale) - kAntClipMargin;
        const int top = floor_to_int(view.y * scale) - kAntClipMargin;
        clip = RectI{left, top, ceil_to_int(view.width * scale) + 2 * kAntClipMargin,
                     ceil_to_int(view.height * scale) + 2 * kAntClipMargin};
    }

    if (show_ants) {
        m_ants_visible = true;
        const RectI box = upright && !drawing ? border_box(bounds, scale) : RectI{};
        if (box.width >= 2 && box.height >= 2) {
            clear_ant_dashes();
            publish_ant_edges(box, clip);
        } else {
            clear_ant_edges();

            std::vector<float> key;
            if (clip) key.insert(key.end(), {float(clip->x), float(clip->y), float(clip->width), float(clip->height)});
            for (const AntOutline& outline : outlines) {
                key.push_back(outline.closed ? 1.0f : 0.0f);
                for (const Point2f& point : outline.points) key.insert(key.end(), {point.x, point.y});
                key.push_back(-1.0f);
            }
            if (key != m_ants_key || m_ant_clip != clip) {
                m_ants_key = std::move(key);
                m_ant_outlines = std::move(outlines);
                m_ant_clip = clip;
                m_ant_dash_frames = {};
                m_ant_dashes_phase = -1;
            }
            publish_ant_dashes_phase();
        }
    } else {
        m_ants_visible = false;
        clear_ant_dashes();
        clear_ant_edges();
    }

    std::vector<SelectionGrip> grips;
    if (visible && bounds.width >= kMinHandleSpan && bounds.height >= kMinHandleSpan &&
        tool == ETool::SELECTION) {
        grips = grip_centres(bounds, scale);
    } else if (text_gripped &&
               (dragging || (text_box.width >= kMinHandleSpan && text_box.height >= kMinHandleSpan))) {
        grips = grip_centres(text_box, scale);
    } else if (shape_gripped) {
        grips = shape_grip_centres(shape, scale);
    }
    m_text_grips_key.clear();
    publish_grips(std::move(grips));
}

}  // namespace lsp
