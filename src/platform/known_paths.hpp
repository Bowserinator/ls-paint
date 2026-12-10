#pragma once

#include <filesystem>
#include <string>
#include <string_view>

#include "platform/env.hpp"
#include "platform/platform_paths.hpp"

namespace lsp {

// Where the per-user settings of the application called `app_name` live:
//   Linux    $XDG_CONFIG_HOME/<name>, or ~/.config/<name>
//   macOS    ~/Library/Application Support/<name>
//   Windows  the roaming AppData folder, /<name>
[[nodiscard]] inline std::filesystem::path config_dir(std::string_view app_name) {
#if defined(_WIN32)
    if (const auto roaming = roaming_settings_dir()) return *roaming / app_name;
    if (const auto appdata = env_path("APPDATA")) return *appdata / app_name;
    if (const auto profile = env_path("USERPROFILE")) return *profile / "AppData" / "Roaming" / app_name;
#elif defined(__APPLE__)
    if (const auto home = env_value("HOME"))
        return std::filesystem::path(*home) / "Library" / "Application Support" / app_name;
#else
    if (const auto xdg = env_value("XDG_CONFIG_HOME")) return std::filesystem::path(*xdg) / app_name;
    if (const auto home = env_value("HOME")) return std::filesystem::path(*home) / ".config" / app_name;
#endif
    return std::filesystem::current_path() / ("." + std::string(app_name));
}

}  // namespace lsp
