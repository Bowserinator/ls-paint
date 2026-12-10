#include "platform/platform_paths.hpp"

#include <string>
#include <string_view>
#include <system_error>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shlobj.h>
#endif

namespace lsp {

#ifdef _WIN32
namespace {

// The system's id for the folder user settings roam in, spelled out so no
// library that defines the ids is needed.
constexpr GUID kRoamingAppDataId = {0x3EB685DB, 0x65F9, 0x4CF6, {0xA0, 0x3A, 0xE3, 0xEF, 0x65, 0x72, 0x9F, 0x3D}};

}  // namespace
#endif

std::optional<std::filesystem::path> executable_path() {
#ifdef _WIN32
    // A path longer than the buffer is cut off, so the buffer grows until it fits.
    std::wstring buffer(MAX_PATH, L'\0');
    for (int attempt = 0; attempt < 8; ++attempt) {
        const DWORD length = ::GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
        if (length == 0) return std::nullopt;
        if (length < buffer.size()) {
            buffer.resize(length);
            return std::filesystem::path(std::move(buffer));
        }
        buffer.resize(buffer.size() * 2);
    }
    return std::nullopt;
#elif defined(__linux__)
    std::error_code error;
    std::filesystem::path path = std::filesystem::read_symlink("/proc/self/exe", error);
    if (error) return std::nullopt;
    // A program replaced while it runs reads back with this suffix.
    constexpr std::string_view kDeleted = " (deleted)";
    std::string name = path.native();
    if (name.ends_with(kDeleted)) path = name.substr(0, name.size() - kDeleted.size());
    return path;
#else
    return std::nullopt;
#endif
}

std::optional<std::filesystem::path> roaming_settings_dir() {
#ifdef _WIN32
    PWSTR folder = nullptr;
    std::optional<std::filesystem::path> result;
    if (::SHGetKnownFolderPath(kRoamingAppDataId, 0, nullptr, &folder) == S_OK && folder != nullptr)
        result = std::filesystem::path(std::wstring(folder));
    ::CoTaskMemFree(folder);
    return result;
#else
    return std::nullopt;
#endif
}

}  // namespace lsp
