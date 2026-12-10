#pragma once

#include <filesystem>
#include <memory>
#include <optional>
#include <utility>

#include "store/settings/codecs.hpp"
#include "store/settings/schema.hpp"
#include "store/store.hpp"

namespace lsp {

// The settings as typed values, kept in a store.
class SettingsRepository {
public:
    explicit SettingsRepository(std::unique_ptr<Store> store) : m_store(std::move(store)) {}

    // What is stored, or nothing when the setting is missing or cannot be read.
    template <typename T>
    [[nodiscard]] std::optional<T> find(const Setting<T>& setting) const {
        const std::optional<std::string> text = m_store->get(setting.key);
        return text ? SettingCodec<T>::decode(*text) : std::nullopt;
    }

    template <typename T>
    [[nodiscard]] T get(const Setting<T>& setting) const {
        return find(setting).value_or(setting.fallback);
    }

    // Returns whether the stored text changed.
    template <typename T>
    bool set(const Setting<T>& setting, const T& value) {
        const std::string text = SettingCodec<T>::encode(value);
        if (m_store->get(setting.key) == text) return false;
        m_store->set(setting.key, text);
        return true;
    }

    template <typename T>
    bool erase(const Setting<T>& setting) {
        return m_store->erase(setting.key);
    }

    void load() { m_store->load(); }
    // Writes what was set to where the store keeps it.
    void commit() const { m_store->save(); }

    [[nodiscard]] bool was_recovered() const noexcept { return m_store->was_recovered(); }
    [[nodiscard]] std::filesystem::path recovery_backup_path() const { return m_store->recovery_backup_path(); }
    [[nodiscard]] Store& store() noexcept { return *m_store; }

private:
    std::unique_ptr<Store> m_store;
};

}  // namespace lsp
