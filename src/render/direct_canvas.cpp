#include "render/direct_canvas.hpp"

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <mutex>
#include <string>

#include "canvas/canvas_backend.hpp"
#include "canvas/gl_canvas_backend.hpp"
#include "gl/gl_context.hpp"
#include "utils/timing.hpp"

namespace lsp {

DirectCanvas::DirectCanvas(AppWindow& window, AppController& controller, std::function<void()> activated,
                           std::function<void(std::string)> failed)
    : m_window(window),
      m_controller(controller),
      m_activated(std::move(activated)),
      m_failed(std::move(failed)) {
    const auto refused = m_window.window().set_rendering_notifier(
        [this](slint::RenderingState state, slint::GraphicsAPI api) { on_rendering(state, api); });
    if (refused)
        std::fprintf(stderr, "ls_paint: the window refused the rendering notifier (error %d)\n", static_cast<int>(*refused));
    else
        std::fprintf(stderr, "ls_paint: rendering notifier installed, waiting for the window to set up\n");
    slint::Timer::single_shot(std::chrono::seconds(2), [this] {
        if (!m_window_set_up)
            std::fprintf(stderr,
                         "ls_paint: the window has reported no OpenGL renderer after 2 s, so the canvas stays on the "
                         "CPU: the window is drawing some other way\n");
    });
    if (refused && canvas_backend_kind_from_environment() == CanvasBackendKind::OpenGL)
        report_failure("The window does not tell about its rendering, so the canvas has no texture to draw with.");
}

void DirectCanvas::report_failure(std::string reason) {
    std::fprintf(stderr, "ls_paint: the canvas is shown as tiles: %s\n", reason.c_str());
    if (!m_failed) return;
    // The event loop says it, not the middle of drawing.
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
            std::fprintf(stderr, "ls_paint: window rendering api %d (%s OpenGL)\n", static_cast<int>(api),
                         api == slint::GraphicsAPI::OpenGL ? "is" : "is not");
            if (api == slint::GraphicsAPI::OpenGL) {
                adopt();
            } else if (canvas_backend_kind_from_environment() == CanvasBackendKind::OpenGL) {
                report_failure("The window is not drawing with OpenGL, so it cannot use a texture of the canvas.");
            }
            break;
        case slint::RenderingState::BeforeRendering:
            if (static bool first = true; first) {
                first = false;
                std::fprintf(stderr, "ls_paint: first frame (canvas on card: %s)\n", m_active ? "yes" : "no");
            }
            if (m_active) show();
            break;
        case slint::RenderingState::RenderingTeardown:
            std::fprintf(stderr, "ls_paint: window rendering torn down\n");
            m_active = false;
            break;
        default: break;
    }
}

void DirectCanvas::adopt() {
    if (canvas_backend_kind_from_environment() != CanvasBackendKind::OpenGL) return;
    // The window's context is current here, which is what the canvas must share
    // its textures with.
    std::string error;
    std::shared_ptr<gl::GlContext> context = gl::GlContext::create_sharing_current(&error);
    if (!context) {
        report_failure("The graphics context could not be shared with the window's: " + error);
        return;
    }
    const std::lock_guard lock(m_controller.document_mutex());
    CanvasDocument& document = m_controller.document();
    std::unique_ptr<GlCanvasBackend> backend =
        GlCanvasBackend::create(document.width(), document.height(), kTransparent, std::move(context), &error);
    if (!backend) {
        report_failure("The canvas could not be made on the shared context: " + error);
        return;
    }
    document.replace_backend(std::move(backend));
    std::fprintf(stderr, "ls_paint: the canvas is painted on the graphics card\n");
    m_active = true;
    m_changed = true;
    // The window is in the middle of setting up its renderer, which must not be
    // asked for anything: what the window shows changes once the event loop runs.
    slint::invoke_from_event_loop([this] {
        m_window.set_direct_active(true);
        if (m_activated) m_activated();
    });
}

void DirectCanvas::show_art() {
    m_art_changed = false;
    const std::lock_guard lock(m_controller.document_mutex());
    const TextureHandle texture = m_controller.document().backend().art_texture();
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
    const timing::Clock::time_point asked = timing::Clock::now();
    m_controller.input().window_waiting() = true;
    const std::lock_guard lock(m_controller.document_mutex());
    m_controller.input().window_waiting() = false;
    const timing::Clock::time_point began = timing::Clock::now();
    timing::add(timing::WindowWait, began - asked);
    const TextureHandle texture = m_controller.document().backend().display_texture(m_level);
    if (!texture.valid()) return;
    m_changed = false;
    m_window.set_direct_canvas(slint::Image::create_from_borrowed_gl_2d_rgba_texture(
        static_cast<std::uint32_t>(texture.id),
        slint::Size<std::uint32_t>{static_cast<std::uint32_t>(texture.width), static_cast<std::uint32_t>(texture.height)}));
    timing::add(timing::Frame, timing::Clock::now() - began);
}

}  // namespace lsp
