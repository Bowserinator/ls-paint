#pragma once

#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include <slint.h>

#include "appwindow.h"
#include "drawing/brushes/brush.hpp"
#include "platform/screen_geometry.hpp"
#include "store/settings/repository.hpp"
#include "ui/brush_sizes.hpp"
#include "ui/color_dialog.hpp"
#include "ui/dialogs.hpp"
#include "ui/text_overlay.hpp"

namespace lsp {

// Synchronizes persistent preferences, recent file lists, custom palettes,
// and window geometry with the settings repository.
class SettingsSync {
public:
    SettingsSync(AppWindow& window, ColorDialogController& colors, DialogsController& dialogs,
                 TextOverlayController& text, BrushSizes& brush_sizes);

    void start();
    void load();
    void save();
    void restore_window_geometry();
    void save_preferences(const DialogsController::Preferences& prefs);
    void save_floating_wheel();

    void note_recent_file(const std::filesystem::path& path);
    void forget_recent_file(const std::filesystem::path& path);
    void publish_recent_files();
    [[nodiscard]] const std::vector<std::filesystem::path>& recent_files() const noexcept { return m_recent_files; }
    [[nodiscard]] std::filesystem::path dialog_directory(const std::filesystem::path& document_default) const;

private:
    struct ToolSizes {
        int pencil = 0;
        BrushSizes::Values brushes{};
        int eraser = 0;
        int shape = 0;

        friend bool operator==(const ToolSizes&, const ToolSizes&) = default;
    };

    struct SettingsSnapshot {
        int x = 0;
        int y = 0;
        int width = 0;
        int height = 0;
        bool rulers = false;
        bool gridlines = false;
        bool status_bar = true;
        bool ribbon = true;
        bool maximized = false;
        std::string family;
        BrushKind brush_kind = BrushKind::Brush;
        ToolSizes tool_sizes;

        friend bool operator==(const SettingsSnapshot&, const SettingsSnapshot&) = default;
    };

    void watch();
    [[nodiscard]] bool has_stored_geometry() const;
    [[nodiscard]] SettingsSnapshot current_settings() const;
    [[nodiscard]] ToolSizes current_tool_sizes() const;
    void restore_tool_sizes();
    [[nodiscard]] bool settings_match_stored() const;
    [[nodiscard]] const ScreenGeometry& screens_for_scale(float scale) const;

    AppWindow& m_window;
    ColorDialogController& m_colors;
    DialogsController& m_dialogs;
    TextOverlayController& m_text;
    BrushSizes& m_brush_sizes;
    std::unique_ptr<SettingsRepository> m_settings;
    slint::Timer m_settings_timer;
    SettingsSnapshot m_stored_settings;
    mutable std::optional<ScreenGeometry> m_cached_screens;
    mutable float m_cached_screen_scale = 0.0f;
    bool m_geometry_restored = false;
    float m_restored_scale = 0.0f;
    bool m_geometry_saved = false;
    std::vector<std::filesystem::path> m_recent_files;
    std::filesystem::path m_last_directory;
};

}  // namespace lsp
