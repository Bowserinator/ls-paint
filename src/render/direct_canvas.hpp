#pragma once

#include <functional>
#include <string>

#include "app/app_controller.hpp"
#include "appwindow.h"

namespace lsp {

// Shows the canvas straight from the graphics card, without reading it back,
// when the window draws with OpenGL on a platform whose contexts can share
// textures. Otherwise it stays off and the canvas is shown as tiles.
class DirectCanvas {
public:
    // `activated` is called once, when the canvas starts being shown directly.
    // `failed` is given the reason when it cannot be, from the event loop.
    DirectCanvas(AppWindow& window, AppController& controller, std::function<void()> activated,
                 std::function<void(std::string)> failed);

    DirectCanvas(const DirectCanvas&) = delete;
    DirectCanvas& operator=(const DirectCanvas&) = delete;

    [[nodiscard]] bool active() const noexcept { return m_active; }

    // Shows the canvas averaged down by 2 to the power of `level`, which keeps
    // a zoomed out canvas from shimmering.
    void set_level(int level);
    // Shows what the canvas holds now.
    void request_frame();
    // Shows the picture the canvas holds for the shape being drawn.
    void request_art();

private:
    void on_rendering(slint::RenderingState state, slint::GraphicsAPI api);
    void adopt();
    // Tells the user why the canvas is shown as tiles.
    void report_failure(std::string reason);
    void show();
    void show_art();

    AppWindow& m_window;
    AppController& m_controller;
    std::function<void()> m_activated;
    std::function<void(std::string)> m_failed;
    bool m_active = false;
    bool m_window_set_up = false;
    bool m_changed = false;
    bool m_art_changed = false;
    int m_level = 0;
};

}  // namespace lsp
