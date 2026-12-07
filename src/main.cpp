#include <slint.h>

#include <chrono>
#include <cstdio>
#include <mutex>
#include <string>

#include "app/app_controller.hpp"
#include "app/command_line.hpp"
#include "app/system_info.hpp"
#include "appwindow.h"
#include "canvas/canvas_backend.hpp"
#include "canvas/gl_canvas_backend.hpp"
#include "io/clipboard.hpp"
#include "ui/ui_state.hpp"
#include "utils/env.hpp"
#include "utils/language.hpp"
#include "utils/timing.hpp"

#ifdef _WIN32
#include <stdlib.h>

#include <windows.h>
#endif

namespace {

void log_canvas_backend(lsp::AppController& controller) {
    const std::lock_guard lock(controller.document_mutex());
    const bool gpu = dynamic_cast<lsp::GlCanvasBackend*>(&controller.document().backend()) != nullptr;
    std::fprintf(stderr, "ls_paint: canvas backend: %s\n", gpu ? "GPU (OpenGL)" : "CPU");
}

}  // namespace

int main(int argc, char** argv) {
    const bool debug = lsp::debug_requested(argc, argv);
    if (debug && !lsp::redirect_output_to_log()) std::fprintf(stderr, "ls_paint: could not open debug.log\n");
    std::fprintf(stderr, "ls_paint: started\n");
    if (debug) lsp::log_system_info();
#if defined(_WIN32)
    // The GPU canvas shares the window's OpenGL context, but Slint's default
    // Windows renderer draws with Direct3D, which has none to share.
    if (lsp::canvas_backend_kind_from_environment() == lsp::CanvasBackendKind::OpenGL) {
        std::string reason;
        if (lsp::opengl_available(&reason)) {
            std::fprintf(stderr, "ls_paint: asking for a window drawn with OpenGL\n");
            slint::select_backend({.graphics_api = slint::GraphicsAPI::OpenGL, .min_opengl_version = {{3, 3}}});
        } else {
            std::fprintf(stderr, "ls_paint: no OpenGL window, the canvas stays on the CPU: %s\n", reason.c_str());
        }
    }
#elif defined(__linux__)
    // Must use desktop opengl
    slint::select_backend(
        {.graphics_api = slint::GraphicsAPI::OpenGL, .min_opengl_version = {{3, 2}}});
#endif
    auto window = AppWindow::create();
    // The interface speaks the language the system is set to, and English when
    // it holds no translation for that one.
    const std::string language = lsp::system_translation();
    std::fprintf(stderr, "ls_paint: interface language \"%s\" (%s=%s)\n", language.empty() ? "en" : language.c_str(),
                 lsp::kLanguageOverrideVariable, lsp::env_value(lsp::kLanguageOverrideVariable).value_or("").c_str());
    if (!language.empty()) (void)slint::select_bundled_translation(language);
    // The canvas cannot make a graphics context before the window exists: with
    // the NVIDIA driver EGL has no display to draw on until it is handed the
    // window's. Paint on the processor until DirectCanvas shares the window's
    // context and moves the canvas onto the card.
    lsp::AppController controller;
    lsp::UiState ui(*window, controller);
    // Window managers match the window to its desktop entry by this id.
    slint::set_xdg_app_id("ls_paint");
    // Some backends drop a position set before the window is shown.
    window->show();
    std::fprintf(stderr, "ls_paint: window scale factor %.2f\n", static_cast<double>(window->window().scale_factor()));
    ui.restore_settings();
    if (const auto file = lsp::startup_file(argc, argv)) (void)ui.open_startup_file(*file);
    slint::Timer timing_timer;
    if (debug) {
        lsp::timing::enabled = true;
        timing_timer.start(slint::TimerMode::Repeated, std::chrono::seconds(1), [] { lsp::timing::report(); });
    }
    // The canvas moves to the card once the window has set up its renderer.
    slint::Timer::single_shot(std::chrono::seconds(1), [&controller] { log_canvas_backend(controller); });
    std::fprintf(stderr, "ls_paint: event loop starting\n");
    window->run();
    lsp::Clipboard::finish_writes();
    log_canvas_backend(controller);
    std::fprintf(stderr, "ls_paint: event loop ended\n");
    return 0;
}

#ifdef _WIN32
// The program runs without a console, so the system starts it here whichever
// toolchain linked it.
int WINAPI WinMain(HINSTANCE, HINSTANCE, LPSTR, int) { return main(__argc, __argv); }
#endif
