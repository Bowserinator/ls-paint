#include "platform/process.hpp"

#include <cstdio>
#include <string>

#include "platform/path_text.hpp"
#include "util/diag/log.hpp"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shellapi.h>
#include <fcntl.h>
#include <io.h>
#include <cstdint>
#include <cstdlib>
#include <exception>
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
    LSP_LOG_INFO("Windows %lu.%lu build %lu", info.dwMajorVersion, info.dwMinorVersion,
                 info.dwBuildNumber);
}

void log_display_adapters() {
    for (DWORD index = 0;; ++index) {
        DISPLAY_DEVICEW device{};
        device.cb = sizeof device;
        if (!::EnumDisplayDevicesW(nullptr, index, &device, 0)) break;
        LSP_LOG_INFO("display %lu: %s [%s]%s%s", index, utf8(device.DeviceString).c_str(),
                     utf8(device.DeviceID).c_str(), (device.StateFlags & DISPLAY_DEVICE_PRIMARY_DEVICE) ? " primary" : "",
                     (device.StateFlags & DISPLAY_DEVICE_ATTACHED_TO_DESKTOP) ? " attached" : "");
    }
}

LONG WINAPI log_exception(EXCEPTION_POINTERS* info) {
    LSP_LOG_ERROR("unhandled exception 0x%08lX at %p", info->ExceptionRecord->ExceptionCode,
                 info->ExceptionRecord->ExceptionAddress);
    return EXCEPTION_CONTINUE_SEARCH;
}

void log_invalid_parameter(const wchar_t*, const wchar_t*, const wchar_t*, unsigned, std::uintptr_t) {
    LSP_LOG_ERROR("invalid parameter passed to the C runtime");
}

void log_terminate() {
    LSP_LOG_ERROR("terminate called");
    std::abort();
}

bool redirect_to_file(const std::filesystem::path& log) {
    const HANDLE file = ::CreateFileW(log.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                      CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    ::SetStdHandle(STD_OUTPUT_HANDLE, file);
    ::SetStdHandle(STD_ERROR_HANDLE, file);
    const int fd = ::_open_osfhandle(reinterpret_cast<std::intptr_t>(file), _O_WRONLY | _O_TEXT);
    if (fd < 0) return false;
    // The standard streams of a program without a console have no descriptor,
    // so they are given one by opening them on the null device first.
    std::FILE* stream = nullptr;
    if (::_wfreopen_s(&stream, L"NUL", L"w", stdout) != 0) return false;
    if (::_wfreopen_s(&stream, L"NUL", L"w", stderr) != 0) return false;
    if (::_fileno(stdout) < 0 || ::_fileno(stderr) < 0) return false;
    if (::_dup2(fd, ::_fileno(stdout)) != 0 || ::_dup2(fd, ::_fileno(stderr)) != 0) return false;
    constexpr char kOpened[] = "ls_paint: log opened\n";
    DWORD written = 0;
    ::WriteFile(file, kOpened, sizeof kOpened - 1, &written, nullptr);
    ::_set_invalid_parameter_handler(log_invalid_parameter);
    ::SetUnhandledExceptionFilter(log_exception);
    std::set_terminate(log_terminate);
    return true;
}
#endif

}  // namespace

std::vector<std::filesystem::path> command_line_arguments(int argc, char** argv) {
    std::vector<std::filesystem::path> result;
#ifdef _WIN32
    (void)argc;
    (void)argv;
    int count = 0;
    LPWSTR* wide = ::CommandLineToArgvW(::GetCommandLineW(), &count);
    if (wide == nullptr) return result;
    for (int i = 1; i < count; ++i) result.emplace_back(wide[i]);
    ::LocalFree(wide);
#else
    for (int i = 1; i < argc; ++i)
        if (argv[i] != nullptr) result.emplace_back(argv[i]);
#endif
    return result;
}

bool redirect_standard_streams(const std::filesystem::path& log) {
#ifdef _WIN32
    if (!redirect_to_file(log)) return false;
#else
    if (std::freopen(log.c_str(), "w", stdout) == nullptr) return false;
    if (std::freopen(log.c_str(), "a", stdout) == nullptr) return false;
    if (std::freopen(log.c_str(), "a", stderr) == nullptr) return false;
#endif
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::setvbuf(stderr, nullptr, _IONBF, 0);
    return true;
}

void log_platform_info() {
#ifdef _WIN32
    log_windows_version();
    log_display_adapters();
#endif
}

bool probes_gpu_before_window() noexcept {
#ifdef _WIN32
    return true;
#else
    return false;
#endif
}

WindowGraphicsRequest window_graphics_request(bool wants_card, bool gpu_available) noexcept {
#if defined(_WIN32)
    if (wants_card && gpu_available) return {true, 3, 3};
    return {};
#elif defined(__linux__)
    (void)wants_card;
    (void)gpu_available;
    return {true, 3, 2};
#else
    (void)wants_card;
    (void)gpu_available;
    return {};
#endif
}

}  // namespace lsp
