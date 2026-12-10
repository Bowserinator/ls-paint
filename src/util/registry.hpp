#pragma once

#include <algorithm>
#include <string_view>
#include <utility>
#include <vector>

namespace lsp {

// Providers of one kind of thing, each with a name and a priority.
template <typename Provider>
class ProviderRegistry {
public:
    struct Entry {
        std::string_view name;
        // Higher priorities are preferred.
        int priority = 0;
        Provider provider;
    };

    explicit ProviderRegistry(std::vector<Entry> entries) : m_entries(std::move(entries)) {
        std::ranges::stable_sort(m_entries, std::greater<>{}, &Entry::priority);
    }

    [[nodiscard]] const Entry* find(std::string_view name) const noexcept {
        const auto found = std::ranges::find(m_entries, name, &Entry::name);
        return found == m_entries.end() ? nullptr : &*found;
    }

    [[nodiscard]] bool contains(std::string_view name) const noexcept { return find(name) != nullptr; }

    // The provider called `preferred`, if there is one, then the others from
    // the highest priority down.
    [[nodiscard]] std::vector<const Entry*> by_preference(std::string_view preferred = {}) const {
        std::vector<const Entry*> order;
        order.reserve(m_entries.size());
        const Entry* first = find(preferred);
        if (first != nullptr) order.push_back(first);
        for (const Entry& entry : m_entries)
            if (&entry != first) order.push_back(&entry);
        return order;
    }

private:
    std::vector<Entry> m_entries;  // best first
};

}  // namespace lsp
