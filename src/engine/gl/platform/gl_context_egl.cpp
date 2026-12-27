#include <dlfcn.h>

#include <cstdio>
#include <string>
#include <string_view>

#include "engine/gl/platform/gl_platform.hpp"

namespace lsp::gl {

namespace {

using EGLDisplay = void*;
using EGLConfig = void*;
using EGLContext = void*;
using EGLSurface = void*;
using EGLNativeDisplayType = void*;
using EGLBoolean = unsigned int;
using EGLint = int;
using EGLenum = unsigned int;

constexpr EGLint kEglNone = 0x3038;
constexpr EGLint kEglSurfaceType = 0x3033;
constexpr EGLint kEglPbufferBit = 0x0001;
constexpr EGLint kEglRenderableType = 0x3040;
constexpr EGLint kEglOpenGlBit = 0x0008;
constexpr EGLint kEglRedSize = 0x3024;
constexpr EGLint kEglGreenSize = 0x3023;
constexpr EGLint kEglBlueSize = 0x3022;
constexpr EGLint kEglAlphaSize = 0x3021;
constexpr EGLint kEglWidth = 0x3057;
constexpr EGLint kEglHeight = 0x3056;
constexpr EGLint kEglContextMajorVersion = 0x3098;
constexpr EGLint kEglContextMinorVersion = 0x30FB;
constexpr EGLint kEglContextProfileMask = 0x30FD;
constexpr EGLint kEglCoreProfileBit = 0x0001;
constexpr EGLenum kEglOpenGlApi = 0x30A2;
constexpr EGLenum kEglOpenGlEsApi = 0x30A0;
constexpr EGLint kEglConfigId = 0x3028;
constexpr EGLint kEglContextClientType = 0x3097;
constexpr EGLint kEglDraw = 0x3059;
constexpr EGLint kEglRead = 0x305A;
constexpr EGLint kEglExtensions = 0x3055;

// The OpenGL version the canvas is written for.
constexpr EGLint kMajorVersion = 3;
constexpr EGLint kMinorVersion = 3;

struct EglFunctions {
    EGLDisplay (*GetDisplay)(EGLNativeDisplayType) = nullptr;
    EGLBoolean (*Initialize)(EGLDisplay, EGLint*, EGLint*) = nullptr;
    EGLBoolean (*Terminate)(EGLDisplay) = nullptr;
    EGLBoolean (*BindApi)(EGLenum) = nullptr;
    EGLBoolean (*ChooseConfig)(EGLDisplay, const EGLint*, EGLConfig*, EGLint, EGLint*) = nullptr;
    EGLContext (*CreateContext)(EGLDisplay, EGLConfig, EGLContext, const EGLint*) = nullptr;
    EGLSurface (*CreatePbufferSurface)(EGLDisplay, EGLConfig, const EGLint*) = nullptr;
    EGLBoolean (*DestroyContext)(EGLDisplay, EGLContext) = nullptr;
    EGLBoolean (*DestroySurface)(EGLDisplay, EGLSurface) = nullptr;
    EGLBoolean (*MakeCurrent)(EGLDisplay, EGLSurface, EGLSurface, EGLContext) = nullptr;
    void* (*GetProcAddress)(const char*) = nullptr;
    EGLint (*GetError)() = nullptr;
    EGLBoolean (*QueryContext)(EGLDisplay, EGLContext, EGLint, EGLint*) = nullptr;
    EGLBoolean (*GetConfigAttrib)(EGLDisplay, EGLConfig, EGLint, EGLint*) = nullptr;
    const char* (*QueryString)(EGLDisplay, EGLint) = nullptr;
    EGLenum (*QueryApi)() = nullptr;
    EGLContext (*GetCurrentContext)() = nullptr;
    EGLDisplay (*GetCurrentDisplay)() = nullptr;
    EGLSurface (*GetCurrentSurface)(EGLint) = nullptr;
};

std::string hex(EGLint value) {
    char text[16];
    std::snprintf(text, sizeof text, "0x%04X", static_cast<unsigned>(value));
    return text;
}

bool has_extension(const char* list, std::string_view wanted) {
    if (list == nullptr) return false;
    std::string_view remaining(list);
    while (!remaining.empty()) {
        const std::size_t start = remaining.find_first_not_of(' ');
        if (start == std::string_view::npos) return false;
        remaining.remove_prefix(start);
        const std::size_t end = remaining.find(' ');
        const std::string_view token = remaining.substr(0, end);
        if (token == wanted) return true;
        if (end == std::string_view::npos) return false;
        remaining.remove_prefix(end);
    }
    return false;
}

class EglContext final : public PlatformContext {
public:
    ~EglContext() override {
        if (m_display != nullptr) {
            if (m_context != nullptr && m_functions.MakeCurrent != nullptr &&
                m_functions.GetCurrentContext != nullptr && m_functions.GetCurrentContext() == m_context) {
                m_functions.MakeCurrent(m_display, nullptr, nullptr, nullptr);
            }
            if (m_context != nullptr) m_functions.DestroyContext(m_display, m_context);
            if (m_surface != nullptr) m_functions.DestroySurface(m_display, m_surface);
            if (m_owns_display) m_functions.Terminate(m_display);
        }
        if (m_gl_library != nullptr) dlclose(m_gl_library);
        if (m_gles_library != nullptr) dlclose(m_gles_library);
        if (m_egl_library != nullptr) dlclose(m_egl_library);
    }

    [[nodiscard]] bool initialize(std::string* error, bool share_with_current) {
        m_egl_library = dlopen("libEGL.so.1", RTLD_NOW | RTLD_LOCAL);
        if (m_egl_library == nullptr) {
            *error = "libEGL is not installed";
            return false;
        }
        m_gl_library = dlopen("libOpenGL.so.0", RTLD_NOW | RTLD_LOCAL);
        if (m_gl_library == nullptr) m_gl_library = dlopen("libGL.so.1", RTLD_NOW | RTLD_LOCAL);

        if (!load_functions()) {
            *error = "libEGL lacks the functions that are needed";
            return false;
        }
        EGLContext shared = nullptr;
        if (share_with_current) {
            // The textures can only be shared on the display of the context
            // they are shared with.
            shared = m_functions.GetCurrentContext();
            m_display = m_functions.GetCurrentDisplay();
            if (shared == nullptr || m_display == nullptr) {
                m_display = nullptr;
                *error = "no EGL context is current to share with";
                return false;
            }
            m_owns_display = false;
            // Textures can only be shared between contexts of the same API, and
            // the surest way to be compatible is to take the same configuration.
            EGLint client = 0;
            if (!m_functions.QueryContext(m_display, shared, kEglContextClientType, &client) ||
                !m_functions.QueryContext(m_display, shared, kEglConfigId, &m_share_config_id)) {
                *error = "EGL cannot tell what kind of context the window draws with";
                return false;
            }
            if (client == static_cast<EGLint>(kEglOpenGlEsApi)) {
                m_es = true;
            } else if (client != static_cast<EGLint>(kEglOpenGlApi)) {
                *error = "the window draws with an OpenGL kind this canvas does not know (client API " +
                         hex(client) + ")";
                return false;
            }
        } else {
            m_display = m_functions.GetDisplay(nullptr);
            EGLint major = 0;
            EGLint minor = 0;
            if (m_display == nullptr || !m_functions.Initialize(m_display, &major, &minor)) {
                m_display = nullptr;
                *error = "EGL has no display to draw on";
                return false;
            }
        }
        // The thread's API is whatever the window put there, and is put back.
        const EGLenum entry_api = m_functions.QueryApi();
        const bool bound = m_functions.BindApi(m_es ? kEglOpenGlEsApi : kEglOpenGlApi) != 0;
        struct Restore {
            EglFunctions& functions;
            EGLenum api;
            ~Restore() {
                if (api != 0) functions.BindApi(api);
            }
        } restore{m_functions, entry_api};
        if (!bound) {
            *error = "EGL does not offer desktop OpenGL";
            return false;
        }

        const EGLint config_attributes[] = {kEglSurfaceType, kEglPbufferBit, kEglRenderableType, kEglOpenGlBit,
                                            kEglRedSize,     8,              kEglGreenSize,      8,
                                            kEglBlueSize,    8,              kEglAlphaSize,      8,
                                            kEglNone};
        const EGLint shared_config_attributes[] = {kEglConfigId, m_share_config_id, kEglNone};
        EGLConfig config = nullptr;
        EGLint count = 0;
        if (!m_functions.ChooseConfig(m_display, shared ? shared_config_attributes : config_attributes, &config, 1,
                                      &count) ||
            count < 1) {
            *error = "EGL has no usable framebuffer configuration";
            return false;
        }
        const EGLint context_attributes[] = {kEglContextMajorVersion,
                                             kMajorVersion,
                                             kEglContextMinorVersion,
                                             kMinorVersion,
                                             kEglContextProfileMask,
                                             kEglCoreProfileBit,
                                             kEglNone};
        // OpenGL ES 3.0 holds everything the canvas does, and a profile is not
        // a thing it has.
        const EGLint es_context_attributes[] = {kEglContextMajorVersion, 3, kEglContextMinorVersion, 0, kEglNone};
        m_context = m_functions.CreateContext(m_display, config, shared,
                                              m_es ? es_context_attributes : context_attributes);
        if (m_context == nullptr) {
            *error = std::string("EGL could not create an ") + (m_es ? "OpenGL ES 3.0" : "OpenGL 3.3") +
                     " context (error " + hex(m_functions.GetError()) + ")";
            return false;
        }
        const EGLint surface_attributes[] = {kEglWidth, 1, kEglHeight, 1, kEglNone};
        if (shared != nullptr) {
            EGLint surface_type = 0;
            if (m_functions.GetConfigAttrib(m_display, config, kEglSurfaceType, &surface_type) &&
                (surface_type & kEglPbufferBit) != 0) {
                m_surface = m_functions.CreatePbufferSurface(m_display, config, surface_attributes);
            }
            if (m_surface != nullptr) return true;
            if (has_extension(m_functions.QueryString(m_display, kEglExtensions), "EGL_KHR_surfaceless_context")) {
                return true;
            }
            *error = "EGL cannot make the shared context current without a pbuffer or surfaceless support";
            return false;
        }
        m_surface = m_functions.CreatePbufferSurface(m_display, config, surface_attributes);
        if (m_surface == nullptr) {
            *error = "EGL could not create a surface (error " + hex(m_functions.GetError()) + ")";
            return false;
        }
        return true;
    }

    bool make_current() override {
        m_previous_api = m_functions.QueryApi();
        m_functions.BindApi(m_es ? kEglOpenGlEsApi : kEglOpenGlApi);
        m_previous_display = m_functions.GetCurrentDisplay();
        m_previous_context = m_functions.GetCurrentContext();
        m_previous_draw = m_functions.GetCurrentSurface(kEglDraw);
        m_previous_read = m_functions.GetCurrentSurface(kEglRead);
        if (m_functions.MakeCurrent(m_display, m_surface, m_surface, m_context) != 0) return true;
        if (m_previous_api != 0) m_functions.BindApi(m_previous_api);
        m_previous_api = 0;
        m_previous_display = nullptr;
        m_previous_context = nullptr;
        m_previous_draw = nullptr;
        m_previous_read = nullptr;
        return false;
    }

    void release() override {
        if (m_previous_context != nullptr && m_previous_display != nullptr) {
            m_functions.MakeCurrent(m_previous_display, m_previous_draw, m_previous_read, m_previous_context);
        } else {
            m_functions.MakeCurrent(m_display, nullptr, nullptr, nullptr);
        }
        if (m_previous_api != 0) m_functions.BindApi(m_previous_api);
        m_previous_api = 0;
        m_previous_display = nullptr;
        m_previous_context = nullptr;
        m_previous_draw = nullptr;
        m_previous_read = nullptr;
    }

    [[nodiscard]] bool is_es() const override { return m_es; }

    void* lookup(const char* name) override {
        if (void* address = m_functions.GetProcAddress(name)) return address;
        // An OpenGL ES context takes its functions from the ES library.
        if (m_es && m_gles_library == nullptr) m_gles_library = dlopen("libGLESv2.so.2", RTLD_NOW | RTLD_LOCAL);
        void* library = m_es ? m_gles_library : m_gl_library;
        return library != nullptr ? dlsym(library, name) : nullptr;
    }

private:
    template <typename Fn>
    bool load(Fn& target, const char* name) {
        target = reinterpret_cast<Fn>(dlsym(m_egl_library, name));
        return target != nullptr;
    }

    bool load_functions() {
        return load(m_functions.GetDisplay, "eglGetDisplay") && load(m_functions.Initialize, "eglInitialize") &&
               load(m_functions.Terminate, "eglTerminate") && load(m_functions.BindApi, "eglBindAPI") &&
               load(m_functions.ChooseConfig, "eglChooseConfig") &&
               load(m_functions.CreateContext, "eglCreateContext") &&
               load(m_functions.CreatePbufferSurface, "eglCreatePbufferSurface") &&
               load(m_functions.DestroyContext, "eglDestroyContext") &&
               load(m_functions.DestroySurface, "eglDestroySurface") &&
               load(m_functions.MakeCurrent, "eglMakeCurrent") &&
               load(m_functions.GetProcAddress, "eglGetProcAddress") && load(m_functions.GetError, "eglGetError") &&
               load(m_functions.QueryContext, "eglQueryContext") &&
               load(m_functions.GetConfigAttrib, "eglGetConfigAttrib") &&
               load(m_functions.QueryString, "eglQueryString") && load(m_functions.QueryApi, "eglQueryAPI") &&
               load(m_functions.GetCurrentContext, "eglGetCurrentContext") &&
               load(m_functions.GetCurrentDisplay, "eglGetCurrentDisplay") &&
               load(m_functions.GetCurrentSurface, "eglGetCurrentSurface");
    }

    void* m_egl_library = nullptr;
    void* m_gl_library = nullptr;
    EglFunctions m_functions;
    EGLDisplay m_display = nullptr;
    EGLContext m_context = nullptr;
    EGLSurface m_surface = nullptr;
    bool m_owns_display = true;
    bool m_es = false;
    void* m_gles_library = nullptr;
    EGLint m_share_config_id = 0;
    EGLenum m_previous_api = 0;
    EGLDisplay m_previous_display = nullptr;
    EGLContext m_previous_context = nullptr;
    EGLSurface m_previous_draw = nullptr;
    EGLSurface m_previous_read = nullptr;
};

}  // namespace

std::unique_ptr<PlatformContext> create_platform_context(std::string* error, bool share_with_current) {
    std::string message;
    auto context = std::make_unique<EglContext>();
    if (!context->initialize(&message, share_with_current)) {
        if (error != nullptr) *error = message;
        return nullptr;
    }
    return context;
}

}  // namespace lsp::gl
