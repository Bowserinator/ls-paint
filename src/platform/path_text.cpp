#include "platform/path_text.hpp"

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

#ifdef _WIN32

// Windows keeps paths as UTF-16, which may hold a lone surrogate that file
// names are allowed to have and UTF-8 is not. The system conversion puts a
// replacement character there where the standard library's would throw.
std::string utf8_from_path(const std::filesystem::path& path) {
    const std::wstring& wide = path.native();
    if (wide.empty()) return {};
    const int length = static_cast<int>(wide.size());
    const int size = ::WideCharToMultiByte(CP_UTF8, 0, wide.data(), length, nullptr, 0, nullptr, nullptr);
    if (size <= 0) return {};
    std::string text(static_cast<std::size_t>(size), '\0');
    ::WideCharToMultiByte(CP_UTF8, 0, wide.data(), length, text.data(), size, nullptr, nullptr);
    return text;
}

std::filesystem::path path_from_utf8(std::string_view text) {
    if (text.empty()) return {};
    const int length = static_cast<int>(text.size());
    const int size = ::MultiByteToWideChar(CP_UTF8, 0, text.data(), length, nullptr, 0);
    if (size <= 0) return {};
    std::wstring wide(static_cast<std::size_t>(size), L'\0');
    ::MultiByteToWideChar(CP_UTF8, 0, text.data(), length, wide.data(), size);
    return std::filesystem::path(std::move(wide));
}

#else

std::string utf8_from_path(const std::filesystem::path& path) {
    // The native text of a POSIX path is the bytes of the name already.
    return path.native();
}

std::filesystem::path path_from_utf8(std::string_view text) { return std::filesystem::path(std::string(text)); }

#endif

}  // namespace lsp
