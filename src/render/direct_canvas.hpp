#pragma once

#include <functional>
#include <string>

#include "appwindow.h"
#include "core/document/engine_port.hpp"
#include "util/diag/telemetry.hpp"

namespace lsp {

// Host interface supplying GPU adoption and exported display textures to DirectCanvas.
class DirectCanvasHost {
public:
    virtual ~DirectCanvasHost() = default;

    [[nodiscard]] virtual bool wants_card() const noexcept = 0;
    [[nodiscard]] virtual bool adopt_shared_gpu(std::string* error) = 0;
    [[nodiscard]] virtual TextureHandle read_display_texture(int level) = 0;
    [[nodiscard]] virtual TextureHandle read_art_texture() = 0;
    [[nodiscard]] virtual TextureHandle read_display_texture_async(int level) { return read_display_texture(level); }
    [[nodiscard]] virtual TextureHandle read_art_texture_async() { return read_art_texture(); }
    virtual void wait_texture_sync(const TextureHandle& /*handle*/) {}
    virtual void release_retired_textures() {}
    virtual void on_window_wait_changed(bool waiting) = 0;
    virtual void record_window_wait(Telemetry::Clock::duration duration) = 0;
    virtual void record_frame(Telemetry::Clock::duration duration) = 0;
};

// Shows the canvas straight from the graphics card when the window uses a compatible
// GPU context, falling back to tile rendering otherwise.
class DirectCanvas {
public:
    DirectCanvas(AppWindow& window, DirectCanvasHost& host, std::function<void()> activated,
                 std::function<void(std::string)> failed);

    DirectCanvas(const DirectCanvas&) = delete;
    DirectCanvas& operator=(const DirectCanvas&) = delete;

    [[nodiscard]] bool active() const noexcept { return m_active; }

    void set_level(int level);
    void request_frame();
    void request_art();

private:
    void on_rendering(slint::RenderingState state, slint::GraphicsAPI api);
    void adopt();
    void report_failure(std::string reason);
    void show();
    void show_art();

    AppWindow& m_window;
    DirectCanvasHost& m_host;
    std::function<void()> m_activated;
    std::function<void(std::string)> m_failed;
    bool m_active = false;
    bool m_window_set_up = false;
    bool m_changed = false;
    bool m_art_changed = false;
    int m_level = 0;
};

}  // namespace lsp
