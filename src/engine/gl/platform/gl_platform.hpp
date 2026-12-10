#pragma once

#include <memory>
#include <string>

#if defined(_WIN32)
#define LSP_GL_APIENTRY __stdcall
#else
#define LSP_GL_APIENTRY
#endif

namespace lsp::gl {

// A window-system OpenGL context that draws to no window.
class PlatformContext {
public:
    virtual ~PlatformContext() = default;

    // Makes the context current for the calling thread. The context that was
    // current there before is made current again by release().
    [[nodiscard]] virtual bool make_current() = 0;
    virtual void release() = 0;
    // Whether this is an OpenGL ES context rather than desktop OpenGL.
    [[nodiscard]] virtual bool is_es() const { return false; }
    // The address of an OpenGL function, or null when the context lacks it.
    [[nodiscard]] virtual void* lookup(const char* name) = 0;
};

// Makes a context for the platform the program was built for. With
// `share_with_current` the context shares its textures with the one that is
// current on the calling thread, which stays current. Returns null and sets
// `error` when the system cannot provide one.
[[nodiscard]] std::unique_ptr<PlatformContext> create_platform_context(std::string* error,
                                                                       bool share_with_current);

}  // namespace lsp::gl
