#include "ui/settings_sync.hpp"

#include <algorithm>
#include <chrono>
#include <optional>
#include <string_view>
#include <system_error>
#include <utility>

#include "app/identity.hpp"
#include "app/runtime_options.hpp"
#include "platform/path_text.hpp"
#include "platform/known_paths.hpp"
#include "platform/platform_paths.hpp"
#include "platform/screen_geometry.hpp"
#include "store/settings/schema.hpp"
#include "store/store_sqlite.hpp"
#include "store/window_settings.hpp"
#include "drawing/tools/text_tool.hpp"
#include "ui/defaults.hpp"
#include "ui/slint_converters.hpp"
#include "util/math.hpp"

namespace lsp {

SettingsSync::SettingsSync(AppWindow& window, ColorDialogController& colors, DialogsController& dialogs,
                           TextOverlayController& text, BrushSizes& brush_sizes)
    : m_window(window),
      m_colors(colors),
      m_dialogs(dialogs),
      m_text(text),
      m_brush_sizes(brush_sizes) {
    m_settings = std::make_unique<SettingsRepository>(
        std::make_unique<SQLiteStore>(config_dir(kAppId) / kStoreFilename));
}

void SettingsSync::start() {
    load();
    m_settings_timer.start(slint::TimerMode::Repeated, std::chrono::seconds(5), [this] { watch(); });
}

const ScreenGeometry& SettingsSync::screens_for_scale(float scale) const {
    const float normalized = scale > 0.0f ? scale : 1.0f;
    if (!m_cached_screens || m_cached_screen_scale != normalized) {
        m_cached_screens = screen_geometry(normalized);
        m_cached_screen_scale = normalized;
    }
    return *m_cached_screens;
}

SettingsSync::SettingsSnapshot SettingsSync::current_settings() const {
    SettingsSnapshot snapshot;
    const slint::Window& window = m_window.window();
    const float scale = window.scale_factor() > 0.0f ? window.scale_factor() : 1.0f;
    const slint::PhysicalPosition position = window.position();
    const slint::PhysicalSize size = window.size();
    const auto to_logical = [scale](int value) { return round_to_int(static_cast<float>(value) / scale); };
    snapshot.x = to_logical(position.x);
    snapshot.y = to_logical(position.y);
    snapshot.width = to_logical(size.width);
    snapshot.height = to_logical(size.height);
    const UserState& user = m_window.global<UserState>();
    snapshot.rulers = user.get_show_rulers();
    snapshot.gridlines = user.get_show_gridlines();
    snapshot.status_bar = user.get_show_status_bar();
    snapshot.ribbon = user.get_show_ribbon();
    snapshot.maximized = window.is_maximized();
    if (snapshot.maximized && m_stored_settings.width > 0) {
        snapshot.x = m_stored_settings.x;
        snapshot.y = m_stored_settings.y;
        snapshot.width = m_stored_settings.width;
        snapshot.height = m_stored_settings.height;
    }
    snapshot.family = std::string(m_window.global<FontStyle>().get_family());
    snapshot.brush_kind = brush_from_slint(m_window.global<ToolOptions>().get_brush_kind());
    snapshot.tool_sizes = current_tool_sizes();
    return snapshot;
}

SettingsSync::ToolSizes SettingsSync::current_tool_sizes() const {
    const ToolOptions& tools = m_window.global<ToolOptions>();
    return {round_to_int(tools.get_pencil_size()), m_brush_sizes.values(),
            round_to_int(tools.get_eraser_size()), round_to_int(tools.get_shape_size())};
}

void SettingsSync::restore_tool_sizes() {
    ToolSizes sizes = current_tool_sizes();
    const auto restore = [this](const Setting<int>& setting, int& size) {
        if (const std::optional<int> stored = m_settings->find(setting))
            size = std::clamp(*stored, 1, kMaxRestoredToolSize);
    };
    restore(settings::pencil_size, sizes.pencil);
    for (std::size_t i = 0; i < sizes.brushes.size(); ++i) {
        restore(settings::brush_size, sizes.brushes[i]);
        restore(settings::brush_type_sizes[i], sizes.brushes[i]);
    }
    restore(settings::eraser_size, sizes.eraser);
    restore(settings::shape_size, sizes.shape);

    const ToolOptions& tools = m_window.global<ToolOptions>();
    tools.set_pencil_size(static_cast<float>(sizes.pencil));
    m_brush_sizes.restore(sizes.brushes);
    tools.set_eraser_size(static_cast<float>(sizes.eraser));
    tools.set_shape_size(static_cast<float>(sizes.shape));
}

bool SettingsSync::settings_match_stored() const {
    const slint::Window& window = m_window.window();
    const bool maximized = window.is_maximized();
    if (maximized != m_stored_settings.maximized) return false;
    if (!maximized || m_stored_settings.width <= 0) {
        const float scale = window.scale_factor() > 0.0f ? window.scale_factor() : 1.0f;
        const auto to_logical = [scale](int value) { return round_to_int(static_cast<float>(value) / scale); };
        const slint::PhysicalPosition position = window.position();
        const slint::PhysicalSize size = window.size();
        if (to_logical(position.x) != m_stored_settings.x || to_logical(position.y) != m_stored_settings.y ||
            to_logical(size.width) != m_stored_settings.width || to_logical(size.height) != m_stored_settings.height)
            return false;
    }
    const UserState& user = m_window.global<UserState>();
    if (user.get_show_rulers() != m_stored_settings.rulers ||
        user.get_show_gridlines() != m_stored_settings.gridlines ||
        user.get_show_status_bar() != m_stored_settings.status_bar ||
        user.get_show_ribbon() != m_stored_settings.ribbon)
        return false;
    if (std::string_view(m_window.global<FontStyle>().get_family()) != m_stored_settings.family) return false;
    if (brush_from_slint(m_window.global<ToolOptions>().get_brush_kind()) != m_stored_settings.brush_kind)
        return false;
    if (current_tool_sizes() != m_stored_settings.tool_sizes) return false;
    return true;
}

bool SettingsSync::has_stored_geometry() const {
    if (!m_settings) return false;
    return m_settings->find(settings::window_x).has_value() ||
           m_settings->find(settings::window_y).has_value() ||
           m_settings->find(settings::window_width).has_value() ||
           m_settings->find(settings::window_height).has_value() ||
           m_settings->find(settings::window_maximized).has_value();
}

void SettingsSync::restore_window_geometry() {
    if (!m_settings || !has_stored_geometry()) return;
    slint::Window& window = m_window.window();
    const float scale = window.scale_factor() > 0.0f ? window.scale_factor() : 1.0f;
    if (m_geometry_restored && m_restored_scale == scale) return;
    const SettingsSnapshot defaults = current_settings();
    const ScreenGeometry& screens = screens_for_scale(scale);
    const RectI geometry = restore_window_settings(
        *m_settings, {defaults.x, defaults.y, defaults.width, defaults.height}, screens.work_areas,
        screens.position_supported);
    m_window.set_minimum_window_width(std::min(620, geometry.width));
    m_window.set_minimum_window_height(std::min(240, geometry.height));
    window.set_size(slint::LogicalSize({static_cast<float>(geometry.width), static_cast<float>(geometry.height)}));
    if (screens.position_supported && !screens.work_areas.empty())
        window.set_position(slint::LogicalPosition({static_cast<float>(geometry.x), static_cast<float>(geometry.y)}));
    if (!m_geometry_restored && m_settings->get(settings::window_maximized)) {
        slint::Timer::single_shot(std::chrono::milliseconds(kRestoreMaximizeDelayMs),
                                  [this] { m_window.window().set_maximized(true); });
    }
    m_geometry_restored = true;
    m_restored_scale = scale;
}

void SettingsSync::load() {
    if (!m_settings) return;

    if (const std::optional<std::string> family = m_settings->find(settings::font_family);
        family && !family->empty()) {
        m_window.global<FontStyle>().set_family(slint::SharedString(*family));
    }
    if (const std::optional<bool> stored = m_settings->find(settings::show_rulers))
        m_window.global<UserState>().set_show_rulers(*stored);
    if (const std::optional<bool> stored = m_settings->find(settings::show_gridlines))
        m_window.global<UserState>().set_show_gridlines(*stored);
    if (const std::optional<bool> stored = m_settings->find(settings::show_status_bar))
        m_window.global<UserState>().set_show_status_bar(*stored);
    if (const std::optional<bool> stored = m_settings->find(settings::show_ribbon))
        m_window.global<UserState>().set_show_ribbon(*stored);

    if (const std::optional<std::string> stored = m_settings->find(settings::brush_kind)) {
        if (const std::optional<BrushKind> kind = brush::from_name(*stored))
            m_window.global<ToolOptions>().set_brush_kind(brush_to_slint(*kind));
    }
    restore_tool_sizes();

    DialogsController::Preferences prefs;
    prefs.keep_transparency = m_settings->get(settings::keep_transparency);
    prefs.show_brush_size_sliders = m_settings->get(settings::show_brush_size_sliders);
    prefs.show_circle_color_picker = m_settings->get(settings::show_circle_color_picker);
    prefs.dark_mode = m_settings->get(settings::dark_mode);
    prefs.material_palette = m_settings->get(settings::material_palette);
    m_dialogs.set_preferences(prefs);

    {
        const UserState& user = m_window.global<UserState>();
        if (const std::optional<int> right = m_settings->find(settings::floating_wheel_right))
            user.set_wheel_right(static_cast<float>(*right));
        if (const std::optional<int> bottom = m_settings->find(settings::floating_wheel_bottom))
            user.set_wheel_bottom(static_cast<float>(*bottom));
        if (const std::optional<int> size = m_settings->find(settings::floating_wheel_size))
            user.set_wheel_size(static_cast<float>(*size));
    }

    if (has_stored_geometry()) restore_window_geometry();

    if (const std::optional<std::vector<std::string>> stored = m_settings->find(settings::recent_files)) {
        for (const std::string& entry : *stored) {
            if (entry.empty()) continue;
            if (m_recent_files.size() >= kMaxRecentFiles) break;
            std::filesystem::path path = path_from_utf8(entry);
            if (!path.empty()) m_recent_files.push_back(std::move(path));
        }
    }
    publish_recent_files();

    if (const std::optional<std::vector<std::string>> stored = m_settings->find(settings::palette_customs))
        m_colors.apply_stored_palette_customs(*stored);
    if (const std::optional<std::vector<std::string>> stored = m_settings->find(settings::dialog_customs))
        m_colors.apply_stored_dialog_customs(*stored);
    if (const std::optional<std::string> stored = m_settings->find(settings::last_directory))
        m_last_directory = path_from_utf8(*stored);

    m_text.sync_font_style();
    m_stored_settings = current_settings();
}

void SettingsSync::save() {
    if (!m_settings) return;
    const SettingsSnapshot snapshot = current_settings();
    const bool geometry_changed =
        !m_geometry_saved || snapshot.x != m_stored_settings.x || snapshot.y != m_stored_settings.y ||
        snapshot.width != m_stored_settings.width || snapshot.height != m_stored_settings.height ||
        snapshot.maximized != m_stored_settings.maximized;
    m_settings->set(settings::window_x, snapshot.x);
    m_settings->set(settings::window_y, snapshot.y);
    m_settings->set(settings::window_width, snapshot.width);
    m_settings->set(settings::window_height, snapshot.height);
    m_settings->set(settings::window_maximized, snapshot.maximized);
    m_settings->set(settings::show_rulers, snapshot.rulers);
    m_settings->set(settings::show_gridlines, snapshot.gridlines);
    m_settings->set(settings::show_status_bar, snapshot.status_bar);
    m_settings->set(settings::show_ribbon, snapshot.ribbon);
    m_settings->set(settings::font_family, std::string(snapshot.family));
    m_settings->set(settings::brush_kind, std::string(brush::name(snapshot.brush_kind)));
    m_settings->set(settings::pencil_size, snapshot.tool_sizes.pencil);
    for (std::size_t i = 0; i < snapshot.tool_sizes.brushes.size(); ++i)
        m_settings->set(settings::brush_type_sizes[i], snapshot.tool_sizes.brushes[i]);
    m_settings->set(settings::eraser_size, snapshot.tool_sizes.eraser);
    m_settings->set(settings::shape_size, snapshot.tool_sizes.shape);
    std::vector<std::string> recent;
    recent.reserve(m_recent_files.size());
    for (const std::filesystem::path& path : m_recent_files) recent.push_back(utf8_from_path(path));
    m_settings->set(settings::recent_files, recent);
    m_settings->set(settings::palette_customs, m_colors.palette_custom_strings());
    m_settings->set(settings::dialog_customs, m_colors.dialog_custom_strings());
    m_settings->set(settings::last_directory, utf8_from_path(m_last_directory));
    if (geometry_changed) {
        const ScreenGeometry& screens = screens_for_scale(m_window.window().scale_factor());
        (void)restore_window_settings(*m_settings, {0, 0, 900, 600}, screens.work_areas, screens.position_supported);
        m_geometry_saved = true;
    }
    m_settings->commit();
    m_stored_settings = snapshot;
    m_colors.clear_dirty();
}

void SettingsSync::save_preferences(const DialogsController::Preferences& prefs) {
    if (!m_settings) return;
    m_settings->set(settings::keep_transparency, prefs.keep_transparency);
    m_settings->set(settings::show_brush_size_sliders, prefs.show_brush_size_sliders);
    m_settings->set(settings::show_circle_color_picker, prefs.show_circle_color_picker);
    m_settings->set(settings::dark_mode, prefs.dark_mode);
    m_settings->set(settings::material_palette, prefs.material_palette);
    m_settings->commit();
}

void SettingsSync::save_floating_wheel() {
    if (!m_settings) return;
    const UserState& user = m_window.global<UserState>();
    m_settings->set(settings::floating_wheel_right, round_to_int(user.get_wheel_right()));
    m_settings->set(settings::floating_wheel_bottom, round_to_int(user.get_wheel_bottom()));
    m_settings->set(settings::floating_wheel_size, round_to_int(user.get_wheel_size()));
    m_settings->commit();
}

void SettingsSync::watch() {
    if (!m_window.window().is_visible()) return;
    if (!m_settings) return;
    if (!settings_match_stored() || m_colors.dirty()) save();
}

void SettingsSync::note_recent_file(const std::filesystem::path& path) {
    if (path.empty()) return;
    const std::filesystem::path ready = std::filesystem::absolute(path).lexically_normal();
    std::erase(m_recent_files, ready);
    m_recent_files.insert(m_recent_files.begin(), ready);
    if (m_recent_files.size() > kMaxRecentFiles) m_recent_files.resize(kMaxRecentFiles);
    const std::filesystem::path folder = ready.parent_path();
    if (!folder.empty()) m_last_directory = folder;
    publish_recent_files();
    save();
}

void SettingsSync::forget_recent_file(const std::filesystem::path& path) {
    if (std::erase(m_recent_files, path) == 0) return;
    publish_recent_files();
    save();
}

void SettingsSync::publish_recent_files() {
    auto model = std::make_shared<slint::VectorModel<slint::SharedString>>();
    for (const std::filesystem::path& path : m_recent_files)
        model->push_back(slint::SharedString(utf8_from_path(path)));
    m_window.global<UserState>().set_recent_files(model);
}

std::filesystem::path SettingsSync::dialog_directory(const std::filesystem::path& document_default) const {
    if (!m_last_directory.empty()) {
        std::error_code ec;
        if (std::filesystem::is_directory(m_last_directory, ec)) return m_last_directory;
    }
    return document_default;
}

}  // namespace lsp
