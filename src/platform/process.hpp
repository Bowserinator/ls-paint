#pragma once

#include <cstdint>
#include <filesystem>
#include <vector>

namespace lsp {

// Graphics backend preferences requested by the current platform.
struct WindowGraphicsRequest {
    bool require_opengl = false;
    std::uint8_t major_version = 3;
    std::uint8_t minor_version = 2;
};

[[nodiscard]] std::vector<std::filesystem::path> command_line_arguments(int argc, char** argv);

bool redirect_standard_streams(const std::filesystem::path& log);

void log_platform_info();

[[nodiscard]] bool probes_gpu_before_window() noexcept;

[[nodiscard]] WindowGraphicsRequest window_graphics_request(bool wants_card, bool gpu_available) noexcept;

}  // namespace lsp
