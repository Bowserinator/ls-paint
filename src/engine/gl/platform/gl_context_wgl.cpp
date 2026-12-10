#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <cstdint>
#include <string>

#include "engine/gl/platform/gl_platform.hpp"

namespace lsp::gl {

namespace {

constexpr int kContextMajorVersion = 0x2091;
constexpr int kContextMinorVersion = 0x2092;
constexpr int kContextProfileMask = 0x9126;
constexpr int kCoreProfileBit = 0x0001;

// The OpenGL version the canvas is written for.
constexpr int kMajorVersion = 3;
constexpr int kMinorVersion = 3;

using CreateContextAttribsFn = HGLRC(WINAPI*)(HDC, HGLRC, const int*);

std::string with_error(const char* message) {
    return std::string(message) + " (Windows error " + std::to_string(GetLastError()) + ")";
}

class WglContext final : public PlatformContext {
public:
    ~WglContext() override {
        wglMakeCurrent(nullptr, nullptr);
        if (m_context != nullptr) wglDeleteContext(m_context);
        if (m_dc != nullptr && m_window != nullptr) ReleaseDC(m_window, m_dc);
        if (m_window != nullptr) DestroyWindow(m_window);
        if (m_library != nullptr) FreeLibrary(m_library);
    }

    [[nodiscard]] bool initialize(std::string* error, bool share_with_current) {
        // Making contexts current below takes the current one away from the
        // thread, so it is noted to be put back.
        const HDC entry_dc = wglGetCurrentDC();
        const HGLRC entry_context = wglGetCurrentContext();
        HGLRC shared = nullptr;
        if (share_with_current) {
            shared = entry_context;
            if (shared == nullptr) {
                *error = "no OpenGL context is current to share with";
                return false;
            }
        }
        const bool made = create(error, shared);
        wglMakeCurrent(entry_dc, entry_context);
        return made;
    }

    [[nodiscard]] bool create(std::string* error, HGLRC shared) {
        m_library = LoadLibraryW(L"opengl32.dll");
        if (m_library == nullptr) {
            *error = with_error("opengl32.dll is not available");
            return false;
        }
        // Drawing needs a window to take the pixel format from, even though
        // nothing is ever drawn to it.
        m_window = CreateWindowExW(0, L"STATIC", L"", WS_POPUP, 0, 0, 1, 1, nullptr, nullptr,
                                   GetModuleHandleW(nullptr), nullptr);
        m_dc = m_window != nullptr ? GetDC(m_window) : nullptr;
        if (m_dc == nullptr) {
            *error = with_error("Windows could not create a window for OpenGL");
            return false;
        }

        PIXELFORMATDESCRIPTOR format{};
        format.nSize = sizeof format;
        format.nVersion = 1;
        format.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL;
        format.iPixelType = PFD_TYPE_RGBA;
        format.cColorBits = 32;
        const int index = ChoosePixelFormat(m_dc, &format);
        if (index == 0 || !SetPixelFormat(m_dc, index, &format)) {
            *error = with_error("Windows has no pixel format for OpenGL");
            return false;
        }

        // The version and profile can only be asked for through an extension
        // function, which in turn needs a context to be found.
        const HGLRC basic = wglCreateContext(m_dc);
        if (basic == nullptr || !wglMakeCurrent(m_dc, basic)) {
            if (basic != nullptr) wglDeleteContext(basic);
            *error = with_error("Windows could not create an OpenGL context");
            return false;
        }
        const auto create_attribs =
            reinterpret_cast<CreateContextAttribsFn>(wglGetProcAddress("wglCreateContextAttribsARB"));
        const int attributes[] = {kContextMajorVersion, kMajorVersion, kContextMinorVersion, kMinorVersion,
                                  kContextProfileMask,  kCoreProfileBit, 0};
        m_context = create_attribs != nullptr ? create_attribs(m_dc, shared, attributes) : nullptr;
        wglMakeCurrent(nullptr, nullptr);
        wglDeleteContext(basic);
        if (m_context == nullptr) {
            *error = with_error("the graphics driver does not offer an OpenGL 3.3 context");
            return false;
        }
        return true;
    }

    bool make_current() override {
        m_previous_dc = wglGetCurrentDC();
        m_previous_context = wglGetCurrentContext();
        return wglMakeCurrent(m_dc, m_context) != FALSE;
    }

    void release() override {
        wglMakeCurrent(m_previous_dc, m_previous_context);
        m_previous_dc = nullptr;
        m_previous_context = nullptr;
    }

    void* lookup(const char* name) override {
        const auto address = reinterpret_cast<std::uintptr_t>(wglGetProcAddress(name));
        // Some drivers answer with small numbers instead of null.
        if (address > 3 && address != static_cast<std::uintptr_t>(-1)) return reinterpret_cast<void*>(address);
        return reinterpret_cast<void*>(GetProcAddress(m_library, name));
    }

private:
    HMODULE m_library = nullptr;
    HWND m_window = nullptr;
    HDC m_dc = nullptr;
    HGLRC m_context = nullptr;
    HDC m_previous_dc = nullptr;
    HGLRC m_previous_context = nullptr;
};

}  // namespace

std::unique_ptr<PlatformContext> create_platform_context(std::string* error, bool share_with_current) {
    std::string message;
    auto context = std::make_unique<WglContext>();
    if (!context->initialize(&message, share_with_current)) {
        if (error != nullptr) *error = message;
        return nullptr;
    }
    return context;
}

}  // namespace lsp::gl
