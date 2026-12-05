#pragma once

#include <filesystem>
#include <optional>

namespace lsp {

// Where the running program's file is, when the system says.
[[nodiscard]] std::optional<std::filesystem::path> executable_path();

// The folder the user's settings roam in on Windows, which the system gives
// whatever the user's name is. Nothing elsewhere.
[[nodiscard]] std::optional<std::filesystem::path> roaming_settings_dir();

}  // namespace lsp
