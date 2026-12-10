#pragma once

#include <filesystem>
#include <optional>
#include <span>
#include <string>

namespace lsp {

struct FileDialogFilter {
    std::string label;
    std::string pattern;
};

// Native file open and save dialog port.
class FileDialogPort {
public:
    virtual ~FileDialogPort() = default;
    [[nodiscard]] virtual bool available() const = 0;
    [[nodiscard]] virtual std::optional<std::filesystem::path> open_file(
        const std::string& title, const std::filesystem::path& directory,
        std::span<const FileDialogFilter> filters) const = 0;
    [[nodiscard]] virtual std::optional<std::filesystem::path> save_file(
        const std::string& title, const std::filesystem::path& default_path,
        std::span<const FileDialogFilter> filters) const = 0;
};

[[nodiscard]] FileDialogPort& native_file_dialog();

}  // namespace lsp
