#include "ui/messages.hpp"

#include <array>
#include <functional>
#include <string_view>

namespace lsp {

namespace {

std::string text_of(const slint::SharedString& text) { return std::string(std::string_view(text)); }

}  // namespace

std::string Messages::untitled() const { return text_of(m_window.global<Strings>().invoke_untitled()); }
std::string Messages::preparing_canvas() const { return text_of(m_window.global<Strings>().invoke_preparing_canvas()); }
std::string Messages::canvas_preview_failed() const { return text_of(m_window.global<Strings>().invoke_canvas_preview_failed()); }
std::string Messages::open() const { return text_of(m_window.global<Strings>().invoke_open()); }
std::string Messages::save_as() const { return text_of(m_window.global<Strings>().invoke_save_as()); }
std::string Messages::paste_from_file() const { return text_of(m_window.global<Strings>().invoke_paste_from_file()); }
std::string Messages::images() const { return text_of(m_window.global<Strings>().invoke_images()); }
std::string Messages::all_files() const { return text_of(m_window.global<Strings>().invoke_all_files()); }
std::string Messages::open_failed() const { return text_of(m_window.global<Strings>().invoke_open_failed()); }
std::string Messages::save_failed() const { return text_of(m_window.global<Strings>().invoke_save_failed()); }
std::string Messages::paste_failed() const { return text_of(m_window.global<Strings>().invoke_paste_failed()); }
std::string Messages::no_file_dialog() const { return text_of(m_window.global<Strings>().invoke_no_file_dialog()); }
std::string Messages::no_file_dialog_text() const { return text_of(m_window.global<Strings>().invoke_no_file_dialog_text()); }
std::string Messages::resize_and_skew() const { return text_of(m_window.global<Strings>().invoke_resize_and_skew()); }
std::string Messages::canvas_not_from_card() const { return text_of(m_window.global<Strings>().invoke_canvas_not_from_card()); }
std::string Messages::card_unusable() const { return text_of(m_window.global<Strings>().invoke_card_unusable()); }

std::string Messages::save_changes_to(const std::string& name) const {
    return text_of(m_window.global<Strings>().invoke_save_changes_to(slint::SharedString(name)));
}

std::string Messages::percentage_hint(int limit) const {
    return text_of(m_window.global<Strings>().invoke_percentage_hint(slint::SharedString(std::to_string(limit))));
}

std::string Messages::pixels_hint(int limit) const {
    return text_of(m_window.global<Strings>().invoke_pixels_hint(slint::SharedString(std::to_string(limit))));
}

std::string Messages::degrees_hint(int limit) const {
    return text_of(m_window.global<Strings>().invoke_degrees_hint(slint::SharedString(std::to_string(limit))));
}

std::string Messages::file_not_found(const std::string& path) const {
    return text_of(m_window.global<Strings>().invoke_file_not_found(slint::SharedString(path)));
}

std::string Messages::localized(const std::string& english) const {
    const Strings& strings = m_window.global<Strings>();
    using Detail = std::function<slint::SharedString(const slint::SharedString&)>;
    // Messages that end in a detail, such as a path.
    const std::array<std::pair<std::string_view, Detail>, 11> with_detail{{
        {"Image too large: ", [&](const auto& d) { return strings.invoke_image_too_large(d); }},
        {"Not a file: ", [&](const auto& d) { return strings.invoke_not_a_file(d); }},
        {"Cannot open: ", [&](const auto& d) { return strings.invoke_cannot_open(d); }},
        {"Cannot decode image: ", [&](const auto& d) { return strings.invoke_cannot_decode(d); }},
        {"Directory does not exist: ", [&](const auto& d) { return strings.invoke_directory_missing(d); }},
        {"Nothing to save: ", [&](const auto& d) { return strings.invoke_nothing_to_save(d); }},
        {"Cannot write ", [&](const auto& d) { return strings.invoke_cannot_write(d); }},
        {"Failed to write ", [&](const auto& d) { return strings.invoke_write_failed(d); }},
        {"Image is larger than the canvas limit: ", [&](const auto& d) { return strings.invoke_beyond_canvas_limit_file(d); }},
        {"Unknown file extension: ", [&](const auto& d) { return strings.invoke_unknown_extension(d); }},
        {"The canvas is shown as tiles instead, which is slower.\n\n", [&](const auto& d) { return strings.invoke_tiles_fallback(d); }},
    }};
    for (const auto& [prefix, translate] : with_detail) {
        if (english.starts_with(prefix)) {
            return text_of(translate(slint::SharedString(english.substr(prefix.size()))));
        }
    }
    static constexpr std::string_view kProcessorFallback = "Painting falls back to the processor.\n\n";
    if (english.starts_with(kProcessorFallback)) {
        return text_of(strings.invoke_processor_fallback(slint::SharedString(english.substr(kProcessorFallback.size()))));
    }
    // Messages that stand alone.
    const std::array<std::pair<std::string_view, Detail>, 8> alone{{
        {"No file name yet", [&](const auto&) { return strings.invoke_no_file_name(); }},
        {"There is nothing to copy", [&](const auto&) { return strings.invoke_nothing_to_copy(); }},
        {"The system clipboard is not available", [&](const auto&) { return strings.invoke_no_clipboard(); }},
        {"There is nothing to paste", [&](const auto&) { return strings.invoke_nothing_to_paste(); }},
        {"The image is larger than the canvas limit", [&](const auto&) { return strings.invoke_beyond_canvas_limit(); }},
        {"The clipboard image is too large to paste", [&](const auto&) { return strings.invoke_clipboard_too_large(); }},
        {"The WebP file is not valid", [&](const auto&) { return strings.invoke_not_valid_webp(); }},
        {"The JPEG XL file is not valid", [&](const auto&) { return strings.invoke_not_valid_jxl(); }},
    }};
    for (const auto& [message, translate] : alone) {
        if (english == message) return text_of(translate({}));
    }
    return english;
}

}  // namespace lsp
