#pragma once

#include "file/filesystem.hpp"

namespace lsp {

// The files of the machine the program runs on.
class NativeFileSystem final : public FileSystem {
public:
    [[nodiscard]] bool is_regular_file(const std::filesystem::path& path) const override;
    [[nodiscard]] bool is_directory(const std::filesystem::path& path) const override;
    [[nodiscard]] Result<std::vector<std::uint8_t>> read_file(const std::filesystem::path& path) const override;
    [[nodiscard]] Result<void> write_file(const std::filesystem::path& path,
                                          std::span<const std::uint8_t> bytes) override;
};

}  // namespace lsp
