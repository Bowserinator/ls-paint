#pragma once

#include <map>
#include <string>

#include "store/store.hpp"

namespace lsp {

// Keeps the settings in memory only.
class MemoryStore final : public Store {
public:
    [[nodiscard]] std::optional<std::string> get(std::string_view key) const override {
        const auto found = m_values.find(std::string(key));
        if (found == m_values.end()) return std::nullopt;
        return found->second;
    }
    void set(std::string_view key, std::string_view value) override {
        m_values[std::string(key)] = std::string(value);
    }
    bool erase(std::string_view key) override { return m_values.erase(std::string(key)) != 0; }
    void load() override {}
    void save() const override {}

private:
    std::map<std::string, std::string> m_values;
};

}  // namespace lsp
