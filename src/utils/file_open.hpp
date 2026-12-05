#pragma once

#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <optional>
#include <vector>

namespace lsp {

enum class FileMode { Read, Write };

// Opens a file by its path with no loss of characters, which fopen on Windows
// has for a name outside the ANSI code page. Null when it cannot be opened.
[[nodiscard]] std::FILE* open_file(const std::filesystem::path& path, FileMode mode);

// Everything in a file, or nothing when it cannot be read.
[[nodiscard]] std::optional<std::vector<std::uint8_t>> read_file(const std::filesystem::path& path);

}  // namespace lsp
