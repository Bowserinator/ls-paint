#include "app/system_info.hpp"

#include <array>
#include <filesystem>
#include <string>
#include <thread>

#include "engine/host.hpp"
#include "platform/env.hpp"
#include "platform/path_text.hpp"
#include "platform/platform_paths.hpp"
#include "platform/process.hpp"
#include "util/diag/log.hpp"

namespace lsp {

bool opengl_available(std::string* reason) {
    if (!probes_gpu_before_window()) return true;
    return EngineHost::gpu_available(reason);
}

void log_system_info() {
    log_platform_info();
    LSP_LOG_INFO("%u hardware threads", std::thread::hardware_concurrency());
    if (const auto exe = executable_path()) LSP_LOG_INFO("executable %s", utf8_from_path(*exe).c_str());
    std::error_code error;
    const std::filesystem::path directory = std::filesystem::current_path(error);
    if (!error) LSP_LOG_INFO("working directory %s", utf8_from_path(directory).c_str());
    for (const char* name : std::array{"SLINT_BACKEND", "SLINT_RENDERER", "SLINT_SCALE_FACTOR", "LS_CANVAS_BACKEND",
                                       "LS_DEBUG", "LSP_TRACE"}) {
        if (const auto value = env_value(name)) LSP_LOG_INFO("%s=%s", name, value->c_str());
    }
    if (probes_gpu_before_window()) {
        std::string reason;
        if (opengl_available(&reason))
            LSP_LOG_INFO("the driver offers an OpenGL context");
        else
            LSP_LOG_WARN("the driver does not offer an OpenGL context: %s", reason.c_str());
    }
}

}  // namespace lsp
