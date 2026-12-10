#pragma once

#include <cstddef>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "engine/gl/gl_api.hpp"
#include "engine/gl/platform/gl_platform.hpp"

namespace lsp::gl {

// The one OpenGL context the canvas draws with. It belongs to no window, so it
// outlives the display's own context. Only one thread uses it at a time.
class GlContext {
public:
    // Returns null and sets `error` when no context could be made.
    [[nodiscard]] static std::unique_ptr<GlContext> create(std::string* error = nullptr);
    // A context that shares its textures with the one current on the calling
    // thread, which is left current. What it holds can be shown by whoever
    // owns that context.
    [[nodiscard]] static std::shared_ptr<GlContext> create_sharing_current(std::string* error = nullptr);
    // The context every canvas in the process draws with. It is made on first
    // use and lives as long as anything holds it.
    [[nodiscard]] static std::shared_ptr<GlContext> shared(std::string* error = nullptr);
    ~GlContext();

    GlContext(const GlContext&) = delete;
    GlContext& operator=(const GlContext&) = delete;

    // Holds the context for the calling thread while it is alive. Scopes may
    // nest. Nothing may call OpenGL outside one.
    class Scope {
    public:
        explicit Scope(GlContext& context);
        ~Scope();

        Scope(const Scope&) = delete;
        Scope& operator=(const Scope&) = delete;

        // Whether the context could be made current.
        [[nodiscard]] bool ok() const noexcept { return m_ok; }

    private:
        GlContext& m_context;
        bool m_ok = false;
    };

    [[nodiscard]] const Api& api() const noexcept { return m_api; }
    [[nodiscard]] const std::string& renderer() const noexcept { return m_renderer; }
    // Whether this is OpenGL ES rather than desktop OpenGL.
    [[nodiscard]] bool is_es() const { return m_platform->is_es(); }
    [[nodiscard]] int max_texture_size() const noexcept { return m_max_texture_size; }

    // Framebuffers that textures are attached to for the moment they are read,
    // cleared or copied.
    [[nodiscard]] UInt read_framebuffer() const noexcept { return m_read_framebuffer; }
    [[nodiscard]] UInt draw_framebuffer() const noexcept { return m_draw_framebuffer; }
    // The vertex array that is bound while drawing without vertex data.
    [[nodiscard]] UInt vertex_array() const noexcept { return m_vertex_array; }

    // Acquires and releases pixel-pack buffers inside a held context scope.
    [[nodiscard]] UInt acquire_pack_buffer(std::ptrdiff_t bytes, std::ptrdiff_t* capacity = nullptr);
    void release_pack_buffer(UInt buffer, std::ptrdiff_t capacity);

    // Whether any OpenGL call since the last check failed.
    [[nodiscard]] bool take_error();

private:
    struct PackBuffer {
        UInt id = 0;
        std::ptrdiff_t capacity = 0;
    };

    GlContext() = default;
    [[nodiscard]] static std::unique_ptr<GlContext> make(std::string* error, bool share_with_current);

    std::unique_ptr<PlatformContext> m_platform;
    std::recursive_mutex m_mutex;
    int m_depth = 0;
    Api m_api;
    std::string m_renderer;
    int m_max_texture_size = 0;
    UInt m_read_framebuffer = 0;
    UInt m_draw_framebuffer = 0;
    UInt m_vertex_array = 0;
    std::vector<PackBuffer> m_pack_pool;
    std::size_t m_pack_pool_bytes = 0;
};

}  // namespace lsp::gl
