#pragma once

#include <filesystem>
#include <optional>
#include <string>

#include "file/codec_registry.hpp"
#include "platform/file_dialog.hpp"

namespace lsp {

// Labels displayed inside file open and save dialogs.
struct PickerWords {
    std::string images = "Images";
    std::string all_files = "All Files";
    std::string save_as = "Save As";
};

[[nodiscard]] bool file_dialogs_available(const FileDialogPort& dialogs = native_file_dialog());

[[nodiscard]] std::optional<std::filesystem::path> pick_image_to_open(
    const std::string& title, const std::filesystem::path& directory, const CodecRegistry& codecs,
    const PickerWords& words = {}, const FileDialogPort& dialogs = native_file_dialog());

[[nodiscard]] std::optional<std::filesystem::path> pick_image_to_save(
    const std::filesystem::path& directory, const std::string& file_name, const CodecRegistry& codecs,
    const PickerWords& words = {}, const FileDialogPort& dialogs = native_file_dialog());

}  // namespace lsp
