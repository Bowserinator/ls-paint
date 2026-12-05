#include <slint.h>

#include "app/app_controller.hpp"
#include "app/command_line.hpp"
#include "appwindow.h"
#include "ui/ui_state.hpp"
#include "utils/language.hpp"

#ifdef _WIN32
#include <stdlib.h>

#include <windows.h>
#endif

int main(int argc, char** argv) {
#if defined(__linux__)
    // Must use desktop opengl
    slint::select_backend(
        {.graphics_api = slint::GraphicsAPI::OpenGL, .min_opengl_version = {{3, 2}}});
#endif
    auto window = AppWindow::create();
    // The interface speaks the language the system is set to, and English when
    // it holds no translation for that one.
    if (const std::string language = lsp::system_translation(); !language.empty())
        (void)slint::select_bundled_translation(language);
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
    ui.restore_settings();
    if (const auto file = lsp::startup_file(argc, argv)) (void)ui.open_startup_file(*file);
    window->run();
    return 0;
}

#ifdef _WIN32
// The program runs without a console, so the system starts it here whichever
// toolchain linked it.
int WINAPI WinMain(HINSTANCE, HINSTANCE, LPSTR, int) { return main(__argc, __argv); }
#endif
