#pragma once

#include <chrono>
#include <filesystem>
#include <memory>
#include <string>

#include <slint.h>

#include "app/app_controller.hpp"
#include "appwindow.h"
#include "platform/pointer_history.hpp"
#include "render/canvas_presenter.hpp"
#include "ui/brush_sizes.hpp"
#include "ui/color_dialog.hpp"
#include "ui/dialogs.hpp"
#include "ui/file_picker.hpp"
#include "ui/messages.hpp"
#include "ui/selection_overlay.hpp"
#include "ui/settings_sync.hpp"
#include "ui/text_overlay.hpp"
#include "ui/view_sync.hpp"
#include "util/diag/debug_stats.hpp"

namespace lsp {

// Coordinates the main window UI controllers and routes Slint callbacks to AppController.
class UiState {
public:
    UiState(AppWindow& window, AppController& controller);
    ~UiState();

    void restore_settings();
    [[nodiscard]] bool open_startup_file(const std::filesystem::path& path);

    [[nodiscard]] lsp_colors::EditColorsWindow& color_window();
    [[nodiscard]] bool color_window_open() const noexcept;
    [[nodiscard]] lsp_confirm::ConfirmDialog& confirm_window();
    [[nodiscard]] bool confirm_window_open() const noexcept;
    [[nodiscard]] lsp_message::MessageDialog& message_window();
    [[nodiscard]] bool message_window_open() const noexcept;
    [[nodiscard]] lsp_resize::ResizeDialog& resize_window();
    [[nodiscard]] bool resize_window_open() const noexcept;

private:
    void sync_colors();
    void sync_shape_style();
    void sync_zoom();
    void do_restyle_shape();
    void refresh(ViewDirty dirty = ViewDirty::All);
    void refresh_throttled(ViewDirty dirty);
    void refresh_move();
    void refresh_hover();
    void apply_zoom(float zoom);

    void start_debug();
    void publish_debug();
    void report_trace();

    void do_file_new();
    void do_file_open();
    void do_file_exit();
    void do_paste();
    void do_paste_from_file();
    void check_clipboard();
    // Paints a waiting shape before the document is saved, replaced or added to.
    void finish_shape();
    void commit_open_text();
    // Whether closing the document now would lose anything.
    [[nodiscard]] bool has_unsaved_work() const;
    void open_recent(int index);
    bool open_path(const std::filesystem::path& path);
    void run_pending();
    bool save_document();
    bool save_document_as();
    void open_document();
    bool ensure_file_dialogs();

    void set_title();
    [[nodiscard]] std::string document_name() const;
    [[nodiscard]] PickerWords picker_words() const;
    void after_document_change();
    void start_blank_canvas();
    [[nodiscard]] bool live_stroke() const;

    AppWindow& m_window;
    Messages m_messages;
    AppController& m_controller;
    bool m_debug = false;
    DebugStats m_debug_stats;
    Counters m_counters;
    Diagnostics m_diagnostics;
    std::unique_ptr<DirectCanvasHost> m_direct_host;
    std::unique_ptr<CanvasPresenter> m_canvas;
    ColorDialogController m_colors;
    DialogsController m_dialogs;
    SelectionOverlayController m_selection_overlay;
    TextOverlayController m_text_overlay;
    BrushSizes m_brush_sizes;
    SettingsSync m_settings;

    slint::Timer m_debug_timer;
    slint::Timer m_lag_timer;
    DebugStats::Clock::time_point m_lag_expected;
    DebugStats::Clock::time_point m_debug_totals_at;
    Counters::Values m_debug_totals{};
    struct CachedDocumentState {
        bool valid = false;
        bool title_valid = false;
        int canvas_width = 0;
        int canvas_height = 0;
        bool transparent_background = false;
        bool has_selection = false;
        bool has_clipboard = false;
        int selection_x = 0;
        int selection_y = 0;
        int selection_width = 0;
        int selection_height = 0;
        std::string title;
        bool modified = false;
    };

    slint::Timer m_trace_timer;
    slint::Timer m_move_timer;
    std::chrono::steady_clock::time_point m_last_refresh;
    bool m_move_pending = false;
    ViewSync m_view_sync;
    CachedDocumentState m_cached_doc;
    bool m_system_clipboard = false;
    std::chrono::steady_clock::time_point m_last_press;
    Point2f m_last_press_position;
    bool m_have_last_press = false;
    ToolId m_last_tool = ToolId::Pencil;
    std::filesystem::path m_pending_path;
    PointerHistory m_pointer_history;
    std::shared_ptr<int> m_lifetime = std::make_shared<int>(0);
};

}  // namespace lsp
