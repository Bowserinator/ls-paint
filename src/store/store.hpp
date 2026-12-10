#pragma once

// A key/value store for settings.

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

namespace lsp {

class Store {
public:
    virtual ~Store() = default;

    [[nodiscard]] virtual std::optional<std::string> get(std::string_view key) const = 0;
    virtual void set(std::string_view key, std::string_view value) = 0;
    virtual bool erase(std::string_view key) = 0;
    virtual void load() = 0;
    virtual void save() const = 0;

    // True if the store found its data corrupted on open and started over, so
    // the settings were reset.
    [[nodiscard]] virtual bool was_recovered() const noexcept { return false; }

    [[nodiscard]] virtual std::filesystem::path recovery_backup_path() const { return {}; }
};

}  // namespace lsp
