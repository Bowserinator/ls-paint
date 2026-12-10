#pragma once

#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <optional>
#include <vector>

namespace lsp {

enum class FileMode { Read, Write };

// Opens a file by its path without losing non-ASCII characters.
[[nodiscard]] std::FILE* open_file(const std::filesystem::path& path, FileMode mode);

// Flushes buffered writes on `file` and syncs them to storage.
[[nodiscard]] bool sync_file(std::FILE* file);

// Reads the entire contents of `path`, or nothing when it cannot be read.
[[nodiscard]] std::optional<std::vector<std::uint8_t>> read_file(const std::filesystem::path& path);

}  // namespace lsp
