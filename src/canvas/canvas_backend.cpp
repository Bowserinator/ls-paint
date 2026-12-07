#include "canvas/canvas_backend.hpp"

#include <cstdio>
#include <mutex>
#include <string>

#include "canvas/cpu_canvas_backend.hpp"
#include "canvas/gl_canvas_backend.hpp"
#include "utils/env.hpp"

namespace lsp {

namespace {

// What went wrong with the card, until someone has told the user.
std::optional<std::string>& backend_notice() {
    static std::optional<std::string> notice;
    return notice;
}

// A backend may be made on any thread.
std::mutex& backend_notice_mutex() {
    static std::mutex mutex;
    return mutex;
}

}  // namespace

std::unique_ptr<ICanvasBackend> create_canvas_backend(CanvasBackendKind kind, int width, int height,
                                                      Rgba8 fill) {
    if (kind == CanvasBackendKind::OpenGL) {
        std::string reason;
        if (std::unique_ptr<GlCanvasBackend> canvas = GlCanvasBackend::create(width, height, fill, &reason))
            return canvas;
        std::fprintf(stderr, "ls_paint: the OpenGL canvas is not available (%s), using the CPU canvas\n",
                     reason.c_str());
        // Kept for the user interface to say once it is up.
        const std::lock_guard lock(backend_notice_mutex());
        if (!backend_notice()) backend_notice() = "Painting falls back to the processor.\n\n" + reason;
    }
    return std::make_unique<CpuCanvasBackend>(width, height, fill);
}

std::optional<std::string> take_backend_notice() {
    const std::lock_guard lock(backend_notice_mutex());
    std::optional<std::string> notice = std::move(backend_notice());
    backend_notice().reset();
    return notice;
}

CanvasBackendKind canvas_backend_kind_from_environment() {
    const std::optional<std::string> name = env_value("LS_CANVAS_BACKEND");
    static const bool logged = [&name] {
        std::fprintf(stderr, "ls_paint: LS_CANVAS_BACKEND=%s\n", name ? name->c_str() : "(unset, OpenGL)");
        return true;
    }();
    (void)logged;
    // The card paints unless it is asked not to, or cannot.
    if (!name || *name == "opengl") return CanvasBackendKind::OpenGL;
    if (*name == "cpu") return CanvasBackendKind::Cpu;
    std::fprintf(stderr, "ls_paint: unknown canvas backend \"%s\", using the OpenGL canvas\n", name->c_str());
    return CanvasBackendKind::OpenGL;
}

}  // namespace lsp
