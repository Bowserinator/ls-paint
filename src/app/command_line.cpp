#include "app/command_line.hpp"

#include <cstdio>
#include <string>
#include <vector>

#include "utils/platform_paths.hpp"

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

constexpr const char* kDebugFlag = "--debug";
constexpr const char* kLogName = "debug.log";

// The arguments after the program's name, in full Unicode.
std::vector<std::filesystem::path> arguments(int argc, char** argv) {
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

bool is_debug_flag(const std::filesystem::path& argument) {
    return argument == std::filesystem::path(kDebugFlag);
}

#ifdef _WIN32
LONG WINAPI log_exception(EXCEPTION_POINTERS* info) {
    std::fprintf(stderr, "ls_paint: unhandled exception 0x%08lX at %p\n", info->ExceptionRecord->ExceptionCode,
                 info->ExceptionRecord->ExceptionAddress);
    return EXCEPTION_CONTINUE_SEARCH;
}

void log_invalid_parameter(const wchar_t*, const wchar_t*, const wchar_t*, unsigned, std::uintptr_t) {
    std::fprintf(stderr, "ls_paint: invalid parameter passed to the C runtime\n");
}

void log_terminate() {
    std::fprintf(stderr, "ls_paint: terminate called\n");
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
    constexpr char kOpened[] = "ls_paint: log opened\r\n";
    DWORD written = 0;
    ::WriteFile(file, kOpened, sizeof kOpened - 1, &written, nullptr);
    ::_set_invalid_parameter_handler(log_invalid_parameter);
    ::SetUnhandledExceptionFilter(log_exception);
    std::set_terminate(log_terminate);
    return true;
}
#endif

}  // namespace

std::optional<std::filesystem::path> startup_file(int argc, char** argv) {
    for (const std::filesystem::path& argument : arguments(argc, argv)) {
        if (argument.empty() || is_debug_flag(argument)) continue;
        return argument;
    }
    return std::nullopt;
}

bool debug_requested(int argc, char** argv) {
    for (const std::filesystem::path& argument : arguments(argc, argv))
        if (is_debug_flag(argument)) return true;
    return false;
}

bool redirect_output_to_log() {
    const std::optional<std::filesystem::path> exe = executable_path();
    const std::filesystem::path log = (exe ? exe->parent_path() : std::filesystem::current_path()) / kLogName;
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

}  // namespace lsp
