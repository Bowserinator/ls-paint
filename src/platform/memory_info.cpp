#include "platform/memory_info.hpp"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <fstream>
#include <string>
#endif

namespace lsp {

std::optional<std::size_t> available_memory_bytes() {
#ifdef _WIN32
    MEMORYSTATUSEX status{};
    status.dwLength = sizeof(status);
    if (!GlobalMemoryStatusEx(&status)) return std::nullopt;
    return static_cast<std::size_t>(status.ullAvailPhys);
#else
    std::ifstream meminfo("/proc/meminfo");
    std::string label;
    std::size_t kibibytes = 0;
    std::string unit;
    while (meminfo >> label >> kibibytes) {
        std::getline(meminfo, unit);
        if (label == "MemAvailable:") return kibibytes * 1024u;
    }
    return std::nullopt;
#endif
}

}  // namespace lsp
