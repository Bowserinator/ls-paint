#pragma once

#include <string>

#include "appwindow.h"

namespace lsp {

// The program's own words, in the language of the interface.
class Messages {
public:
    explicit Messages(AppWindow& window) : m_window(window) {}

    [[nodiscard]] std::string untitled() const;
    [[nodiscard]] std::string preparing_canvas() const;
    [[nodiscard]] std::string canvas_preview_failed() const;
    [[nodiscard]] std::string save_changes_to(const std::string& name) const;

    [[nodiscard]] std::string open() const;
    [[nodiscard]] std::string save_as() const;
    [[nodiscard]] std::string paste_from_file() const;
    [[nodiscard]] std::string images() const;
    [[nodiscard]] std::string all_files() const;
    [[nodiscard]] std::string open_failed() const;
    [[nodiscard]] std::string save_failed() const;
    [[nodiscard]] std::string paste_failed() const;
    [[nodiscard]] std::string no_file_dialog() const;
    [[nodiscard]] std::string no_file_dialog_text() const;
    [[nodiscard]] std::string resize_and_skew() const;
    [[nodiscard]] std::string image_properties() const;
    [[nodiscard]] std::string percentage_hint(int limit) const;
    [[nodiscard]] std::string pixels_hint(int limit) const;
    [[nodiscard]] std::string degrees_hint(int limit) const;
    [[nodiscard]] std::string canvas_not_from_card() const;
    [[nodiscard]] std::string card_unusable() const;
    [[nodiscard]] std::string file_not_found(const std::string& path) const;

    // A message the lower layers wrote in English, in the language of the
    // interface. A message that is not one of theirs comes back as it is.
    [[nodiscard]] std::string localized(const std::string& english) const;

private:
    AppWindow& m_window;
};

}  // namespace lsp
