#pragma once

#include <cstdint>
#include <filesystem>
#include <span>
#include <vector>

#include "util/error.hpp"

namespace lsp {

// The files the application reads and writes.
class FileSystem {
public:
    virtual ~FileSystem() = default;

    [[nodiscard]] virtual bool is_regular_file(const std::filesystem::path& path) const = 0;
    [[nodiscard]] virtual bool is_directory(const std::filesystem::path& path) const = 0;
    [[nodiscard]] virtual Result<std::vector<std::uint8_t>> read_file(const std::filesystem::path& path) const = 0;
    // Replaces the file, or makes it.
    [[nodiscard]] virtual Result<void> write_file(const std::filesystem::path& path,
                                                  std::span<const std::uint8_t> bytes) = 0;
};

}  // namespace lsp
