#include "app/command_line.hpp"

#include <vector>

#include "platform/platform_paths.hpp"
#include "platform/process.hpp"

namespace lsp {
namespace {

constexpr const char* kDebugFlag = "--debug";
constexpr const char* kLogName = "debug.log";

bool is_debug_flag(const std::filesystem::path& argument) {
    return argument == std::filesystem::path(kDebugFlag);
}

}  // namespace

std::optional<std::filesystem::path> startup_file(int argc, char** argv) {
    for (const std::filesystem::path& argument : command_line_arguments(argc, argv)) {
        if (argument.empty() || is_debug_flag(argument)) continue;
        return argument;
    }
    return std::nullopt;
}

bool debug_requested(int argc, char** argv) {
    for (const std::filesystem::path& argument : command_line_arguments(argc, argv))
        if (is_debug_flag(argument)) return true;
    return false;
}

bool redirect_output_to_log() {
    const std::optional<std::filesystem::path> exe = executable_path();
    const std::filesystem::path log = (exe ? exe->parent_path() : std::filesystem::current_path()) / kLogName;
    return redirect_standard_streams(log);
}

}  // namespace lsp
