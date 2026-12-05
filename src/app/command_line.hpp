#pragma once

#include <filesystem>
#include <optional>

namespace lsp {

// The file named by the first argument that is not a flag, if there is one.
// File names keep their full Unicode spelling on every platform.
[[nodiscard]] std::optional<std::filesystem::path> startup_file(int argc, char** argv);

// Whether the program was started with --debug.
[[nodiscard]] bool debug_requested(int argc, char** argv);

// Sends stdout and stderr to debug.log beside the executable, replacing any
// earlier log. Returns false when the file cannot be opened.
bool redirect_output_to_log();

}  // namespace lsp
