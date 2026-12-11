#include <slint.h>

#include <chrono>
#include <mutex>
#include <string>

#include "app/app_controller.hpp"
#include "app/command_line.hpp"
#include "app/runtime_options.hpp"
#include "app/system_info.hpp"
#include "appwindow.h"
#include "platform/clipboard.hpp"
#include "platform/env.hpp"
#include "platform/language.hpp"
#include "platform/process.hpp"
#include "ui/ui_state.hpp"
#include "util/diag/log.hpp"
#include "util/diag/telemetry.hpp"

namespace {

void log_canvas_backend(lsp::AppController& controller) {
    const std::lock_guard lock(controller.document_mutex());
    LSP_LOG_INFO("canvas engine: %.*s", static_cast<int>(controller.document().engine().info().name.size()),
                 controller.document().engine().info().name.data());
}

}  // namespace

int lsp_application_main(int argc, char** argv) {
    const bool debug = lsp::debug_requested(argc, argv);
    if (debug && !lsp::redirect_output_to_log()) LSP_LOG_WARN("could not open debug.log");
    LSP_LOG_INFO("started");
    if (debug) lsp::log_system_info();

    const lsp::RuntimeOptions options = lsp::read_runtime_options();
    std::string gpu_reason;
    const bool gpu_ok =
        !lsp::probes_gpu_before_window() || !options.wants_card() || lsp::opengl_available(&gpu_reason);
    if (options.wants_card() && !gpu_ok)
        LSP_LOG_WARN("no OpenGL window, the canvas stays on the CPU: %s", gpu_reason.c_str());
    const lsp::WindowGraphicsRequest graphics = lsp::window_graphics_request(options.wants_card(), gpu_ok);
    if (graphics.require_opengl) {
        LSP_LOG_INFO("asking for a window drawn with OpenGL");
        slint::select_backend(
            {.graphics_api = slint::GraphicsAPI::OpenGL,
             .min_opengl_version = {{graphics.major_version, graphics.minor_version}}});
    }

    auto window = AppWindow::create();
    const std::string language = lsp::system_translation();
    LSP_LOG_INFO("interface language \"%s\" (%s=%s)", language.empty() ? "en" : language.c_str(),
                 lsp::kLanguageOverrideVariable, lsp::env_value(lsp::kLanguageOverrideVariable).value_or("").c_str());
    const bool translated = !language.empty() && slint::select_bundled_translation(language);
    if (!language.empty() && !translated)
        LSP_LOG_WARN("no translation \"%s\" is built into the program", language.c_str());
    window->set_rtl(translated && lsp::is_rtl_language(language));

    lsp::AppController controller(options);
    lsp::UiState ui(*window, controller);
    slint::set_xdg_app_id("ls_paint");
    window->show();
    LSP_LOG_INFO("window scale factor %.2f", static_cast<double>(window->window().scale_factor()));
    ui.restore_settings();
    if (const auto file = lsp::startup_file(argc, argv)) (void)ui.open_startup_file(*file);

    slint::Timer timing_timer;
    if (debug) {
        controller.telemetry().enable();
        timing_timer.start(slint::TimerMode::Repeated, std::chrono::seconds(1),
                           [&controller] { controller.telemetry().report(); });
    }
    slint::Timer::single_shot(std::chrono::seconds(1), [&controller] { log_canvas_backend(controller); });
    LSP_LOG_INFO("event loop starting");
    window->run();
    lsp::Clipboard::finish_writes();
    log_canvas_backend(controller);
    LSP_LOG_INFO("event loop ended");
    return 0;
}

int main(int argc, char** argv) {
    return lsp_application_main(argc, argv);
}
