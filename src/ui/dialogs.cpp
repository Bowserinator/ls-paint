#include "ui/dialogs.hpp"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cmath>
#include <ctime>
#include <filesystem>
#include <string_view>
#include <system_error>
#include <utility>

#include "core/limits.hpp"
#include "ui/slint_converters.hpp"
#include "util/math.hpp"
#include "util/measure.hpp"
#include "util/strings.hpp"

namespace lsp {

namespace {

constexpr int kPercent = 100;
constexpr int kMaxSkewDegrees = 89;

[[nodiscard]] int parse_resize_field(const slint::SharedString& text) {
    const std::string_view value(text);
    constexpr std::size_t kMaxDigits = 7;
    if (value.empty() || value.size() > kMaxDigits ||
        !std::ranges::all_of(value, [](char c) { return c >= '0' && c <= '9'; }))
        return 0;
    return parse_int(value).value_or(0);
}

[[nodiscard]] int resized_extent(int field, int base, bool percentage) {
    const long long pixels = percentage ? (static_cast<long long>(base) * field + kPercent / 2) / kPercent : field;
    return pixels >= 1 && pixels <= kMaxCanvasDimension ? static_cast<int>(pixels) : 0;
}

[[nodiscard]] int converted_field(int value, int base, bool to_percentage) {
    if (base <= 0) return value;
    const long long converted = to_percentage ? (static_cast<long long>(value) * kPercent + base / 2) / base
                                              : (static_cast<long long>(value) * base + kPercent / 2) / kPercent;
    return static_cast<int>(std::clamp<long long>(converted, 1, 9999999));
}

[[nodiscard]] std::optional<float> parse_skew_field(const slint::SharedString& text) {
    const std::optional<int> degrees = parse_int(std::string_view(text));
    if (!degrees || std::abs(*degrees) > kMaxSkewDegrees) return std::nullopt;
    return static_cast<float>(*degrees);
}

[[nodiscard]] LengthUnit length_unit(lsp_properties::EMeasureUnit unit) {
    switch (unit) {
        case lsp_properties::EMeasureUnit::Inches: return LengthUnit::Inches;
        case lsp_properties::EMeasureUnit::Centimeters: return LengthUnit::Centimeters;
        case lsp_properties::EMeasureUnit::Pixels: break;
    }
    return LengthUnit::Pixels;
}

// When the file was last written, in local time. Empty when there is no file.
[[nodiscard]] std::string last_saved_text(const std::filesystem::path& path) {
    std::error_code error;
    const std::filesystem::file_time_type written = std::filesystem::last_write_time(path, error);
    if (error) return {};
    const auto on_system_clock = std::chrono::time_point_cast<std::chrono::system_clock::duration>(
        written - std::filesystem::file_time_type::clock::now() + std::chrono::system_clock::now());
    const std::time_t time = std::chrono::system_clock::to_time_t(on_system_clock);
    std::tm local{};
#ifdef _WIN32
    if (localtime_s(&local, &time) != 0) return {};
#else
    if (localtime_r(&time, &local) == nullptr) return {};
#endif
    char text[32];
    return std::string(text, std::strftime(text, sizeof(text), "%Y-%m-%d %H:%M", &local));
}

// The file's size in the largest fitting unit. Empty when there is no file.
[[nodiscard]] std::string file_size_text(const std::filesystem::path& path) {
    std::error_code error;
    const std::uintmax_t bytes = std::filesystem::file_size(path, error);
    if (error) return {};
    constexpr std::uintmax_t kBytesPerKiB = 1024;
    if (bytes < kBytesPerKiB) return std::to_string(bytes) + " bytes";
    const bool large = bytes >= kBytesPerMiB;
    const double amount = static_cast<double>(bytes) / static_cast<double>(large ? kBytesPerMiB : kBytesPerKiB);
    char text[32];
    const std::to_chars_result written =
        std::to_chars(text, text + sizeof(text), amount, std::chars_format::fixed, 2);
    return std::string(text, written.ptr) + (large ? " MB" : " KB");
}

}  // namespace

DialogsController::DialogsController(AppWindow& window, AppController& controller, Messages& messages,
                                     std::function<std::string()> document_name,
                                     std::function<bool()> save_document, std::function<void()> run_pending,
                                     std::function<void(const Preferences&)> on_preferences_applied,
                                     std::function<void(const Preferences&)> on_preferences_saved,
                                     std::function<void()> on_resize_applied,
                                     std::function<void(int, int)> on_canvas_size_chosen)
    : m_window(window),
      m_controller(controller),
      m_messages(messages),
      m_document_name(std::move(document_name)),
      m_save_document(std::move(save_document)),
      m_run_pending(std::move(run_pending)),
      m_on_preferences_applied(std::move(on_preferences_applied)),
      m_on_preferences_saved(std::move(on_preferences_saved)),
      m_on_resize_applied(std::move(on_resize_applied)),
      m_on_canvas_size_chosen(std::move(on_canvas_size_chosen)) {}

void DialogsController::set_preferences(const Preferences& prefs) {
    m_preferences = prefs;
    apply_preferences();
}

void DialogsController::apply_preferences() {
    const UserState& user = m_window.global<UserState>();
    user.set_keep_transparency(m_preferences.keep_transparency);
    user.set_show_brush_size_sliders(m_preferences.show_brush_size_sliders);
    user.set_show_circle_color_picker(m_preferences.show_circle_color_picker);
    m_window.set_dark_mode(m_preferences.dark_mode);
    m_window.set_canvas_checker(checkerboard_image(m_preferences.dark_mode));
    m_controller.set_keep_transparency(m_preferences.keep_transparency);
    theme_dialog(m_about_window);
    theme_dialog(m_confirm_window);
    theme_dialog(m_message_window);
    theme_dialog(m_resize_window);
    theme_dialog(m_properties_window);
    theme_dialog(m_settings_window);
    if (m_on_preferences_applied) m_on_preferences_applied(m_preferences);
}

void DialogsController::ensure_about_window() {
    if (m_about_window) return;
    m_about_window = lsp_about::AboutWindow::create();
    theme_dialog(m_about_window);
    (**m_about_window).on_closed([this] {
        if (m_about_window) (*m_about_window)->hide();
    });
}

void DialogsController::open_about() {
    ensure_about_window();
    (*m_about_window)->show();
    center_dialog(m_window, (*m_about_window)->window());
}

void DialogsController::ensure_settings_window() {
    if (m_settings_window) return;
    m_settings_window = lsp_settings::SettingsWindow::create();
    theme_dialog(m_settings_window);
    lsp_settings::SettingsWindow& window = **m_settings_window;
    window.on_options_changed([this] { settings_window_changed(); });
    window.on_closed([this] {
        if (m_settings_window) (*m_settings_window)->hide();
    });
}

void DialogsController::open_settings() {
    ensure_settings_window();
    lsp_settings::SettingsWindow& window = **m_settings_window;
    window.set_keep_transparency(m_preferences.keep_transparency);
    window.set_show_brush_size_sliders(m_preferences.show_brush_size_sliders);
    window.set_show_circle_color_picker(m_preferences.show_circle_color_picker);
    window.set_dark_mode(m_preferences.dark_mode);
    window.set_material_palette(m_preferences.material_palette);
    window.show();
    center_dialog(m_window, window.window());
}

void DialogsController::settings_window_changed() {
    if (!m_settings_window) return;
    const lsp_settings::SettingsWindow& window = **m_settings_window;
    m_preferences.keep_transparency = window.get_keep_transparency();
    m_preferences.show_brush_size_sliders = window.get_show_brush_size_sliders();
    m_preferences.show_circle_color_picker = window.get_show_circle_color_picker();
    m_preferences.dark_mode = window.get_dark_mode();
    m_preferences.material_palette = window.get_material_palette();
    apply_preferences();
    if (m_on_preferences_saved) m_on_preferences_saved(m_preferences);
}

void DialogsController::ensure_confirm_window() {
    if (m_confirm_window) return;
    m_confirm_window = lsp_confirm::ConfirmDialog::create();
    theme_dialog(m_confirm_window);
    lsp_confirm::ConfirmDialog& dialog = **m_confirm_window;
    dialog.on_accepted([this] {
        close_confirm_window();
        if (m_save_document && !m_save_document()) {
            m_pending = PendingAction::None;
            return;
        }
        if (m_run_pending) m_run_pending();
    });
    dialog.on_discarded([this] {
        close_confirm_window();
        if (m_run_pending) m_run_pending();
    });
    dialog.on_cancelled([this] {
        close_confirm_window();
        m_pending = PendingAction::None;
    });
    dialog.window().on_close_requested([this] {
        m_pending = PendingAction::None;
        m_window.invoke_focus_app();
        return slint::CloseRequestResponse::HideWindow;
    });
}

void DialogsController::close_confirm_window() { hide_dialog(m_window, m_confirm_window); }

lsp_confirm::ConfirmDialog& DialogsController::confirm_window() {
    ensure_confirm_window();
    return **m_confirm_window;
}

bool DialogsController::confirm_window_open() const noexcept { return is_shown(m_confirm_window); }

void DialogsController::ask_unsaved(PendingAction action) {
    m_pending = action;
    // Recreate on each prompt so dialog button layout stays consistent across platforms.
    if (m_confirm_window) {
        (*m_confirm_window)->hide();
        m_confirm_window.reset();
    }
    ensure_confirm_window();
#if defined(__GNUC__) && !defined(__clang__)
#    pragma GCC diagnostic push
#    pragma GCC diagnostic ignored "-Wmaybe-uninitialized"
#endif
    (*m_confirm_window)->set_message(slint::SharedString(m_messages.save_changes_to(m_document_name())));
#if defined(__GNUC__) && !defined(__clang__)
#    pragma GCC diagnostic pop
#endif
    (*m_confirm_window)->show();
    center_dialog(m_window, (*m_confirm_window)->window());
}

void DialogsController::ensure_message_window() {
    if (m_message_window) return;
    m_message_window = lsp_message::MessageDialog::create();
    theme_dialog(m_message_window);
    (*m_message_window)->on_accepted([this] { close_message_window(); });
}

void DialogsController::close_message_window() { hide_dialog(m_window, m_message_window); }

lsp_message::MessageDialog& DialogsController::message_window() {
    ensure_message_window();
    return **m_message_window;
}

bool DialogsController::message_window_open() const noexcept { return is_shown(m_message_window); }

void DialogsController::show_message(const std::string& title, const std::string& text) {
    ensure_message_window();
    (*m_message_window)->set_heading(slint::SharedString(title));
    (*m_message_window)->set_text(slint::SharedString(text));
    (*m_message_window)->show();
    center_dialog(m_window, (*m_message_window)->window());
}

void DialogsController::ensure_resize_window() {
    if (m_resize_window) return;
    m_resize_window = lsp_resize::ResizeDialog::create();
    theme_dialog(m_resize_window);
    lsp_resize::ResizeDialog& dialog = **m_resize_window;
    dialog.on_accepted([this] { do_resize_ok(); });
    dialog.on_cancelled([this] { close_resize_window(); });
    dialog.on_unit_changed([this] { do_resize_unit_changed(); });
    dialog.on_horizontal_edited([this] { do_resize_link(true); });
    dialog.on_vertical_edited([this] { do_resize_link(false); });
    dialog.window().on_close_requested([this] {
        close_resize_window();
        return slint::CloseRequestResponse::HideWindow;
    });
}

void DialogsController::close_resize_window() { hide_dialog(m_window, m_resize_window); }

lsp_resize::ResizeDialog& DialogsController::resize_window() {
    ensure_resize_window();
    return **m_resize_window;
}

bool DialogsController::resize_window_open() const noexcept { return is_shown(m_resize_window); }

void DialogsController::open_resize() {
    ensure_resize_window();
    const CanvasDocument& document = m_controller.document();
    const RectI selection = document.selection().bounds();
    const bool on_selection = document.selection().active() && !selection.empty();
    m_resize_base_width = on_selection ? selection.width : document.width();
    m_resize_base_height = on_selection ? selection.height : document.height();

    lsp_resize::ResizeDialog& dialog = **m_resize_window;
    dialog.set_by_percentage(true);
    dialog.set_horizontal_text("100");
    dialog.set_vertical_text("100");
    dialog.set_keep_aspect(true);
    dialog.set_skew_horizontal_text("0");
    dialog.set_skew_vertical_text("0");
    dialog.show();
    center_dialog(m_window, dialog.window());
}

void DialogsController::do_resize_unit_changed() {
    lsp_resize::ResizeDialog& dialog = resize_window();
    const bool percentage = dialog.get_by_percentage();
    const int horizontal = parse_resize_field(dialog.get_horizontal_text());
    const int vertical = parse_resize_field(dialog.get_vertical_text());
    dialog.set_horizontal_text(slint::SharedString(std::to_string(
        horizontal == 0 ? (percentage ? kPercent : m_resize_base_width)
                        : converted_field(horizontal, m_resize_base_width, percentage))));
    dialog.set_vertical_text(slint::SharedString(std::to_string(
        vertical == 0 ? (percentage ? kPercent : m_resize_base_height)
                      : converted_field(vertical, m_resize_base_height, percentage))));
}

void DialogsController::do_resize_link(bool from_horizontal) {
    lsp_resize::ResizeDialog& dialog = resize_window();
    if (!dialog.get_keep_aspect()) return;
    const int field = parse_resize_field(from_horizontal ? dialog.get_horizontal_text()
                                                         : dialog.get_vertical_text());
    if (field == 0) return;

    int other = field;
    if (!dialog.get_by_percentage()) {
        const int from_base = from_horizontal ? m_resize_base_width : m_resize_base_height;
        const int to_base = from_horizontal ? m_resize_base_height : m_resize_base_width;
        other = static_cast<int>(std::clamp<long long>(
            (static_cast<long long>(field) * to_base + from_base / 2) / std::max(from_base, 1), 1,
            kMaxCanvasDimension));
    }
    const slint::SharedString text(std::to_string(other));
    if (from_horizontal)
        dialog.set_vertical_text(text);
    else
        dialog.set_horizontal_text(text);
}

void DialogsController::do_resize_ok() {
    lsp_resize::ResizeDialog& dialog = resize_window();
    const bool percentage = dialog.get_by_percentage();
    const int width = resized_extent(parse_resize_field(dialog.get_horizontal_text()),
                                     m_resize_base_width, percentage);
    const int height = resized_extent(parse_resize_field(dialog.get_vertical_text()),
                                      m_resize_base_height, percentage);
    if (width == 0 || height == 0) {
        show_message(m_messages.resize_and_skew(), percentage ? m_messages.percentage_hint(kMaxCanvasDimension)
                                                              : m_messages.pixels_hint(kMaxCanvasDimension));
        return;
    }
    const std::optional<float> skew_horizontal = parse_skew_field(dialog.get_skew_horizontal_text());
    const std::optional<float> skew_vertical = parse_skew_field(dialog.get_skew_vertical_text());
    if (!skew_horizontal || !skew_vertical) {
        show_message(m_messages.resize_and_skew(), m_messages.degrees_hint(kMaxSkewDegrees));
        return;
    }
    close_resize_window();
    m_controller.resize_and_skew(width, height, -*skew_horizontal, -*skew_vertical,
                                 to_rgba(m_window.global<UserState>().get_secondary_color()));
    if (m_on_resize_applied) m_on_resize_applied();
}

void DialogsController::ensure_properties_window() {
    if (m_properties_window) return;
    m_properties_window = lsp_properties::ImagePropertiesDialog::create();
    theme_dialog(m_properties_window);
    lsp_properties::ImagePropertiesDialog& dialog = **m_properties_window;
    dialog.on_accepted([this] { do_properties_ok(); });
    dialog.on_cancelled([this] { close_properties_window(); });
    dialog.on_unit_changed([this] { show_properties_size(); });
    dialog.on_width_edited([this] { do_properties_edit(true); });
    dialog.on_height_edited([this] { do_properties_edit(false); });
    dialog.on_rejects_key([this](const slint::SharedString& key) {
        return types_non_length(std::string_view(key), length_unit((*m_properties_window)->get_unit()));
    });
    dialog.on_defaults_requested([this] {
        m_properties_width = kDefaultPropertiesWidth;
        m_properties_height = kDefaultPropertiesHeight;
        show_properties_size();
    });
    dialog.window().on_close_requested([this] {
        close_properties_window();
        return slint::CloseRequestResponse::HideWindow;
    });
}

void DialogsController::close_properties_window() { hide_dialog(m_window, m_properties_window); }

void DialogsController::open_image_properties() {
    ensure_properties_window();
    const CanvasDocument& document = m_controller.document();
    m_properties_width = document.width();
    m_properties_height = document.height();

    lsp_properties::ImagePropertiesDialog& dialog = **m_properties_window;
    const std::filesystem::path& path = m_controller.current_path();
    dialog.set_last_saved(slint::SharedString(last_saved_text(path)));
    dialog.set_size_on_disk(slint::SharedString(file_size_text(path)));
    dialog.set_resolution(slint::SharedString(std::to_string(std::lround(kPixelsPerInch)) + " DPI"));
    show_properties_size();
    dialog.show();
    center_dialog(m_window, dialog.window());
}

// Writes the size in the chosen unit. An entry that was not valid goes back to
// the canvas's own size.
void DialogsController::show_properties_size() {
    if (!m_properties_window) return;
    if (m_properties_width == 0) m_properties_width = m_controller.document().width();
    if (m_properties_height == 0) m_properties_height = m_controller.document().height();
    lsp_properties::ImagePropertiesDialog& dialog = **m_properties_window;
    const LengthUnit unit = length_unit(dialog.get_unit());
    dialog.set_width_text(slint::SharedString(format_length(m_properties_width, unit)));
    dialog.set_height_text(slint::SharedString(format_length(m_properties_height, unit)));
}

// Takes in what was typed or pasted into a size field.
void DialogsController::do_properties_edit(bool width) {
    lsp_properties::ImagePropertiesDialog& dialog = **m_properties_window;
    const LengthUnit unit = length_unit(dialog.get_unit());
    const slint::SharedString entered = width ? dialog.get_width_text() : dialog.get_height_text();
    const std::string text = clamped_length_text(std::string_view(entered), unit, kMaxCanvasDimension);
    if (text != std::string_view(entered)) {
        if (width)
            dialog.set_width_text(slint::SharedString(text));
        else
            dialog.set_height_text(slint::SharedString(text));
    }
    (width ? m_properties_width : m_properties_height) =
        parse_length(text, unit, kMaxCanvasDimension).value_or(0);
}

void DialogsController::do_properties_ok() {
    if (m_properties_width == 0 || m_properties_height == 0) {
        show_message(m_messages.image_properties(), m_messages.pixels_hint(kMaxCanvasDimension));
        return;
    }
    close_properties_window();
    if (m_on_canvas_size_chosen) m_on_canvas_size_chosen(m_properties_width, m_properties_height);
}

}  // namespace lsp
