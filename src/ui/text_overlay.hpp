#pragma once

#include <cstddef>
#include <functional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <slint.h>

#include "app/app_controller.hpp"
#include "appwindow.h"
#include "util/diag/debug_stats.hpp"
#include "util/types.hpp"

namespace lsp {

// Manages the active text box overlay, font family filtering, preview rasterization,
// and inline span styling.
class TextOverlayController {
public:
    TextOverlayController(AppWindow& window, AppController& controller, Diagnostics diagnostics,
                          std::function<void()> on_refresh);

    void publish_font_families(std::string_view query);
    void sync_font_style();
    void update_overlay();
    void publish_preview(std::string_view text);
    void commit_text(const std::string& text);
    void cancel_text();
    void toggle_style(EFontToggle toggle);
    void recolor_text(const slint::Color& color);
    void edge_left();

    [[nodiscard]] bool text_open() const noexcept;
    [[nodiscard]] bool grabs(Point2f position, float zoom) const noexcept;

private:
    void report_cancelled();
    void ensure_preview_scale(std::string_view family);
    [[nodiscard]] std::pair<std::size_t, std::size_t> text_selection() const;
    void show_text_style();

    AppWindow& m_window;
    AppController& m_controller;
    Diagnostics m_diagnostics;
    std::function<void()> m_on_refresh;
    std::vector<std::string> m_font_families;
    bool m_families_loaded = false;
    std::string m_preview_scale_family;
    bool m_text_was_visible = false;
    std::string m_text_preview_key;
    std::string m_text_last;
    float m_text_auto_width = 0.0f;
    float m_text_auto_height = 0.0f;
};

}  // namespace lsp
