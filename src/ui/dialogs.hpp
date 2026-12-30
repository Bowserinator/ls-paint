#pragma once

#include <functional>
#include <optional>
#include <string>

#include <slint.h>

#include "about-window.h"
#include "app/app_controller.hpp"
#include "appwindow.h"
#include "confirm-dialog.h"
#include "image-properties-dialog.h"
#include "message-dialog.h"
#include "resize-dialog.h"
#include "settings-window.h"
#include "ui/messages.hpp"

namespace lsp {

// Owns the modal and auxiliary windows (About, Settings, Confirm, Message, Resize & Skew, Image Properties).
class DialogsController {
public:
    struct Preferences {
        bool keep_transparency = false;
        bool show_brush_size_sliders = false;
        bool show_circle_color_picker = false;
        bool dark_mode = false;
        bool material_palette = false;
    };

    enum class PendingAction { None, Exit, New, Open, OpenRecent };

    DialogsController(AppWindow& window, AppController& controller, Messages& messages,
                      std::function<std::string()> document_name, std::function<bool()> save_document,
                      std::function<void()> run_pending,
                      std::function<void(const Preferences&)> on_preferences_applied,
                      std::function<void(const Preferences&)> on_preferences_saved,
                      std::function<void()> on_resize_applied,
                      std::function<void(int width, int height)> on_canvas_size_chosen);

    void open_about();
    void open_settings();
    void open_resize();
    void open_image_properties();
    void show_message(const std::string& title, const std::string& text);
    void ask_unsaved(PendingAction action);

    [[nodiscard]] PendingAction pending() const noexcept { return m_pending; }
    void set_pending(PendingAction action) noexcept { m_pending = action; }
    PendingAction take_pending() noexcept { return std::exchange(m_pending, PendingAction::None); }

    [[nodiscard]] const Preferences& preferences() const noexcept { return m_preferences; }
    void set_preferences(const Preferences& prefs);
    void apply_preferences();

    [[nodiscard]] lsp_confirm::ConfirmDialog& confirm_window();
    [[nodiscard]] bool confirm_window_open() const noexcept;
    [[nodiscard]] lsp_message::MessageDialog& message_window();
    [[nodiscard]] bool message_window_open() const noexcept;
    [[nodiscard]] lsp_resize::ResizeDialog& resize_window();
    [[nodiscard]] bool resize_window_open() const noexcept;

private:
    void ensure_about_window();
    void ensure_settings_window();
    void settings_window_changed();
    void ensure_confirm_window();
    void close_confirm_window();
    void ensure_message_window();
    void close_message_window();
    void ensure_resize_window();
    void close_resize_window();
    void do_resize_ok();
    void do_resize_unit_changed();
    void do_resize_link(bool from_horizontal);
    void ensure_properties_window();
    void close_properties_window();
    void do_properties_ok();
    void do_properties_edit(bool width);
    void show_properties_size();

    template <typename Handle>
    void theme_dialog(Handle& dialog) {
        if (dialog) {
            (*dialog)->set_dark_mode(m_preferences.dark_mode);
            (*dialog)->set_rtl(m_window.get_rtl());
        }
    }

    AppWindow& m_window;
    AppController& m_controller;
    Messages& m_messages;
    std::function<std::string()> m_document_name;
    std::function<bool()> m_save_document;
    std::function<void()> m_run_pending;
    std::function<void(const Preferences&)> m_on_preferences_applied;
    std::function<void(const Preferences&)> m_on_preferences_saved;
    std::function<void()> m_on_resize_applied;
    std::function<void(int, int)> m_on_canvas_size_chosen;

    std::optional<slint::ComponentHandle<lsp_about::AboutWindow>> m_about_window;
    std::optional<slint::ComponentHandle<lsp_settings::SettingsWindow>> m_settings_window;
    std::optional<slint::ComponentHandle<lsp_confirm::ConfirmDialog>> m_confirm_window;
    std::optional<slint::ComponentHandle<lsp_message::MessageDialog>> m_message_window;
    std::optional<slint::ComponentHandle<lsp_resize::ResizeDialog>> m_resize_window;
    std::optional<slint::ComponentHandle<lsp_properties::ImagePropertiesDialog>> m_properties_window;
    Preferences m_preferences;
    PendingAction m_pending = PendingAction::None;
    int m_resize_base_width = 0;
    int m_resize_base_height = 0;
    // The entered canvas size in pixels, zero while an entry is not valid.
    int m_properties_width = 0;
    int m_properties_height = 0;
};

}  // namespace lsp
