#include "platform/file_dialog.hpp"

#include <vector>

#include "platform/path_text.hpp"
#include "portable-file-dialogs.h"

namespace lsp {
namespace {

std::vector<std::string> raw_filters(std::span<const FileDialogFilter> filters) {
    std::vector<std::string> flat;
    flat.reserve(filters.size() * 2);
    for (const FileDialogFilter& filter : filters) {
        flat.push_back(filter.label);
        flat.push_back(filter.pattern);
    }
    return flat;
}

class NativeFileDialog final : public FileDialogPort {
public:
    [[nodiscard]] bool available() const override { return pfd::settings::available(); }

    [[nodiscard]] std::optional<std::filesystem::path> open_file(
        const std::string& title, const std::filesystem::path& directory,
        std::span<const FileDialogFilter> filters) const override {
        const std::vector<std::string> chosen =
            pfd::open_file(title, utf8_from_path(directory / ""), raw_filters(filters)).result();
        if (chosen.empty()) return std::nullopt;
        std::filesystem::path path = path_from_utf8(chosen.front());
        if (path.empty()) return std::nullopt;
        return path;
    }

    [[nodiscard]] std::optional<std::filesystem::path> save_file(
        const std::string& title, const std::filesystem::path& default_path,
        std::span<const FileDialogFilter> filters) const override {
        const std::string chosen =
            pfd::save_file(title, utf8_from_path(default_path), raw_filters(filters)).result();
        if (chosen.empty()) return std::nullopt;
        std::filesystem::path path = path_from_utf8(chosen);
        if (path.empty()) return std::nullopt;
        return path;
    }
};

}  // namespace

FileDialogPort& native_file_dialog() {
    static NativeFileDialog dialog;
    return dialog;
}

}  // namespace lsp
