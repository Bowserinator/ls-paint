#include "render/direct_canvas.hpp"

#include <chrono>
#include <cstdint>
#include <string>
#include <utility>

#include "util/diag/log.hpp"

namespace lsp {

DirectCanvas::DirectCanvas(AppWindow& window, DirectCanvasHost& host, std::function<void()> activated,
                           std::function<void(std::string)> failed)
    : m_window(window),
      m_host(host),
      m_activated(std::move(activated)),
      m_failed(std::move(failed)) {
    const auto refused = m_window.window().set_rendering_notifier(
        [this](slint::RenderingState state, slint::GraphicsAPI api) { on_rendering(state, api); });
    if (refused)
        LSP_LOG_WARN("the window refused the rendering notifier (error %d)", static_cast<int>(*refused));
    else
        LSP_LOG_DEBUG("rendering notifier installed, waiting for the window to set up");
    slint::Timer::single_shot(std::chrono::seconds(2), [this] {
        if (!m_window_set_up)
            LSP_LOG_INFO("the window has reported no OpenGL renderer after 2 s, so the canvas stays on the "
                         "CPU: the window is drawing some other way");
    });
    if (refused && m_host.wants_card())
        report_failure("The window does not tell about its rendering, so the canvas has no texture to draw with.");
}

void DirectCanvas::report_failure(std::string reason) {
    LSP_LOG_WARN("the canvas is shown as tiles: %s", reason.c_str());
    if (!m_failed) return;
    slint::invoke_from_event_loop([failed = m_failed, reason = std::move(reason)] {
        failed("The canvas is shown as tiles instead, which is slower.\n\n" + reason);
    });
}

void DirectCanvas::set_level(int level) {
    if (level == m_level) return;
    m_level = level;
    request_frame();
}

void DirectCanvas::request_frame() {
    if (!m_active) return;
    m_changed = true;
    m_window.window().request_redraw();
}

void DirectCanvas::request_art() {
    if (!m_active) return;
    m_art_changed = true;
    m_window.window().request_redraw();
}

void DirectCanvas::on_rendering(slint::RenderingState state, slint::GraphicsAPI api) {
    switch (state) {
        case slint::RenderingState::RenderingSetup:
            m_window_set_up = true;
            LSP_LOG_INFO("window rendering api %d (%s OpenGL)", static_cast<int>(api),
                         api == slint::GraphicsAPI::OpenGL ? "is" : "is not");
            if (api == slint::GraphicsAPI::OpenGL) {
                adopt();
            } else if (m_host.wants_card()) {
                report_failure("The window is not drawing with OpenGL, so it cannot use a texture of the canvas.");
            }
            break;
        case slint::RenderingState::BeforeRendering:
            if (static bool first = true; first) {
                first = false;
                LSP_LOG_DEBUG("first frame (canvas on card: %s)", m_active ? "yes" : "no");
            }
            if (m_active) show();
            break;
        case slint::RenderingState::AfterRendering:
            if (m_active) m_host.release_retired_textures();
            break;
        case slint::RenderingState::RenderingTeardown:
            LSP_LOG_DEBUG("window rendering torn down");
            m_active = false;
            m_window.set_direct_canvas(slint::Image());
            m_window.global<ShapeOverlay>().set_art(slint::Image());
            m_host.release_retired_textures();
            break;
        default: break;
    }
}

void DirectCanvas::adopt() {
    if (!m_host.wants_card()) return;
    std::string error;
    if (!m_host.adopt_shared_gpu(&error)) {
        report_failure("The graphics context could not be shared with the window's: " + error);
        return;
    }
    LSP_LOG_INFO("the canvas is painted on the graphics card");
    m_active = true;
    m_changed = true;
    slint::invoke_from_event_loop([this] {
        m_window.set_direct_active(true);
        if (m_activated) m_activated();
    });
}

void DirectCanvas::show_art() {
    m_art_changed = false;
    const TextureHandle texture = m_host.read_art_texture();
    auto& overlay = m_window.global<ShapeOverlay>();
    if (!texture.valid()) {
        overlay.set_art(slint::Image());
        return;
    }
    overlay.set_art(slint::Image::create_from_borrowed_gl_2d_rgba_texture(
        static_cast<std::uint32_t>(texture.id),
        slint::Size<std::uint32_t>{static_cast<std::uint32_t>(texture.width), static_cast<std::uint32_t>(texture.height)}));
}

void DirectCanvas::show() {
    if (m_art_changed) show_art();
    if (!m_changed) return;
    const Telemetry::Clock::time_point asked = Telemetry::Clock::now();
    m_host.on_window_wait_changed(true);
    const TextureHandle texture = m_host.read_display_texture(m_level);
    const Telemetry::Clock::time_point began = Telemetry::Clock::now();
    m_host.on_window_wait_changed(false);
    m_host.record_window_wait(began - asked);
    if (!texture.valid()) return;
    m_changed = false;
    m_window.set_direct_canvas(slint::Image::create_from_borrowed_gl_2d_rgba_texture(
        static_cast<std::uint32_t>(texture.id),
        slint::Size<std::uint32_t>{static_cast<std::uint32_t>(texture.width), static_cast<std::uint32_t>(texture.height)}));
    m_host.record_frame(Telemetry::Clock::now() - began);
}

}  // namespace lsp
