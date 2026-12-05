#include "app/system_info.hpp"

#include <array>
#include <cstdio>
#include <filesystem>
#include <string>
#include <thread>

#include "gl/gl_context.hpp"
#include "utils/env.hpp"
#include "utils/path_text.hpp"
#include "utils/platform_paths.hpp"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace lsp {

namespace {

#ifdef _WIN32
std::string utf8(const wchar_t* text) {
    return utf8_from_path(std::filesystem::path(text));
}

void log_windows_version() {
    using RtlGetVersionFn = LONG(WINAPI*)(OSVERSIONINFOW*);
    const HMODULE ntdll = ::GetModuleHandleW(L"ntdll.dll");
    const auto get_version =
        ntdll != nullptr ? reinterpret_cast<RtlGetVersionFn>(::GetProcAddress(ntdll, "RtlGetVersion")) : nullptr;
    OSVERSIONINFOW info{};
    info.dwOSVersionInfoSize = sizeof info;
    if (get_version == nullptr || get_version(&info) != 0) return;
    std::fprintf(stderr, "ls_paint: Windows %lu.%lu build %lu\n", info.dwMajorVersion, info.dwMinorVersion,
                 info.dwBuildNumber);
}

void log_display_adapters() {
    for (DWORD index = 0;; ++index) {
        DISPLAY_DEVICEW device{};
        device.cb = sizeof device;
        if (!::EnumDisplayDevicesW(nullptr, index, &device, 0)) break;
        std::fprintf(stderr, "ls_paint: display %lu: %s [%s]%s%s\n", index, utf8(device.DeviceString).c_str(),
                     utf8(device.DeviceID).c_str(), (device.StateFlags & DISPLAY_DEVICE_PRIMARY_DEVICE) ? " primary" : "",
                     (device.StateFlags & DISPLAY_DEVICE_ATTACHED_TO_DESKTOP) ? " attached" : "");
    }
}
#endif

}  // namespace

bool opengl_available(std::string* reason) {
#ifdef _WIN32
    return gl::GlContext::create(reason) != nullptr;
#else
    (void)reason;
    return true;
#endif
}

void log_system_info() {
#ifdef _WIN32
    log_windows_version();
#endif
    std::fprintf(stderr, "ls_paint: %u hardware threads\n", std::thread::hardware_concurrency());
    if (const auto exe = executable_path()) std::fprintf(stderr, "ls_paint: executable %s\n", utf8_from_path(*exe).c_str());
    std::error_code error;
    const std::filesystem::path directory = std::filesystem::current_path(error);
    if (!error) std::fprintf(stderr, "ls_paint: working directory %s\n", utf8_from_path(directory).c_str());
    for (const char* name : std::array{"SLINT_BACKEND", "SLINT_RENDERER", "SLINT_SCALE_FACTOR", "LS_CANVAS_BACKEND", "LS_DEBUG",
                                       "LSP_TRACE"})
        if (const auto value = env_value(name)) std::fprintf(stderr, "ls_paint: %s=%s\n", name, value->c_str());
#ifdef _WIN32
    log_display_adapters();
    std::string reason;
    if (opengl_available(&reason))
        std::fprintf(stderr, "ls_paint: the driver offers an OpenGL context\n");
    else
        std::fprintf(stderr, "ls_paint: the driver does not offer an OpenGL context: %s\n", reason.c_str());
#endif
}

}  // namespace lsp
