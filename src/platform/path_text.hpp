#pragma once

#include <filesystem>
#include <string>
#include <string_view>

namespace lsp {

// A path as UTF-8, whatever the platform's native encoding is. Text that is
// not valid in either encoding comes out with replacement characters instead
// of raising an error.
[[nodiscard]] std::string utf8_from_path(const std::filesystem::path& path);

[[nodiscard]] std::filesystem::path path_from_utf8(std::string_view text);

}  // namespace lsp
