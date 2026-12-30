#include "ui/messages.hpp"

#include <array>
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
std::string Messages::image_properties() const { return text_of(m_window.global<Strings>().invoke_image_properties()); }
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
    using DetailFn = slint::SharedString (*)(const Strings&, const slint::SharedString&);
    static constexpr std::array<std::pair<std::string_view, DetailFn>, 12> kWithDetail{{
        {"Image too large: ", [](const Strings& s, const slint::SharedString& d) { return s.invoke_image_too_large(d); }},
        {"Not a file: ", [](const Strings& s, const slint::SharedString& d) { return s.invoke_not_a_file(d); }},
        {"Cannot open: ", [](const Strings& s, const slint::SharedString& d) { return s.invoke_cannot_open(d); }},
        {"Cannot decode image: ", [](const Strings& s, const slint::SharedString& d) { return s.invoke_cannot_decode(d); }},
        {"Directory does not exist: ", [](const Strings& s, const slint::SharedString& d) { return s.invoke_directory_missing(d); }},
        {"Nothing to save: ", [](const Strings& s, const slint::SharedString& d) { return s.invoke_nothing_to_save(d); }},
        {"Cannot write ", [](const Strings& s, const slint::SharedString& d) { return s.invoke_cannot_write(d); }},
        {"Failed to write ", [](const Strings& s, const slint::SharedString& d) { return s.invoke_write_failed(d); }},
        {"Image is larger than the canvas limit: ", [](const Strings& s, const slint::SharedString& d) { return s.invoke_beyond_canvas_limit_file(d); }},
        {"Unknown file extension: ", [](const Strings& s, const slint::SharedString& d) { return s.invoke_unknown_extension(d); }},
        {"The canvas is shown as tiles instead, which is slower.\n\n", [](const Strings& s, const slint::SharedString& d) { return s.invoke_tiles_fallback(d); }},
        {"Painting falls back to the processor.\n\n", [](const Strings& s, const slint::SharedString& d) { return s.invoke_processor_fallback(d); }},
    }};
    for (const auto& [prefix, translate] : kWithDetail) {
        if (english.starts_with(prefix)) {
            return text_of(translate(strings, slint::SharedString(std::string_view(english).substr(prefix.size()))));
        }
    }
    using PlainFn = slint::SharedString (*)(const Strings&);
    static constexpr std::array<std::pair<std::string_view, PlainFn>, 8> kAlone{{
        {"No file name yet", [](const Strings& s) { return s.invoke_no_file_name(); }},
        {"There is nothing to copy", [](const Strings& s) { return s.invoke_nothing_to_copy(); }},
        {"The system clipboard is not available", [](const Strings& s) { return s.invoke_no_clipboard(); }},
        {"There is nothing to paste", [](const Strings& s) { return s.invoke_nothing_to_paste(); }},
        {"The image is larger than the canvas limit", [](const Strings& s) { return s.invoke_beyond_canvas_limit(); }},
        {"The clipboard image is too large to paste", [](const Strings& s) { return s.invoke_clipboard_too_large(); }},
        {"The WebP file is not valid", [](const Strings& s) { return s.invoke_not_valid_webp(); }},
        {"The JPEG XL file is not valid", [](const Strings& s) { return s.invoke_not_valid_jxl(); }},
    }};
    for (const auto& [message, translate] : kAlone) {
        if (english == message) return text_of(translate(strings));
    }
    return english;
}

}  // namespace lsp
