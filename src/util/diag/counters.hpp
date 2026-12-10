#pragma once

#include <array>
#include <atomic>
#include <cstddef>

namespace lsp {

// Counts how often the interface was refreshed and how many images were built
// for the renderer to upload. Safe to bump from any thread.
class Counters {
public:
    enum Counter { Refresh, Hover, OverlayImage, TileImage, TileRow, ImageFrom, Recovered, Count };
    using Values = std::array<unsigned, Count>;

    // `periodic` keeps the counts that take_periodic() hands out, `totals` the
    // ones that total() reads. A counter that is off costs nothing to bump.
    Counters(bool periodic, bool totals) : m_periodic(periodic), m_totals(totals) {}

    Counters(const Counters&) = delete;
    Counters& operator=(const Counters&) = delete;

    void bump(Counter counter) noexcept {
        const auto index = static_cast<std::size_t>(counter);
        if (m_periodic) m_counts[index].fetch_add(1, std::memory_order_relaxed);
        if (m_totals) m_running[index].fetch_add(1, std::memory_order_relaxed);
    }

    [[nodiscard]] bool periodic() const noexcept { return m_periodic; }

    // The counts since the last call.
    [[nodiscard]] Values take_periodic() noexcept {
        Values values{};
        for (std::size_t i = 0; i < values.size(); ++i) values[i] = m_counts[i].exchange(0, std::memory_order_relaxed);
        return values;
    }

    // Every count since the start.
    [[nodiscard]] Values total() const noexcept {
        Values values{};
        for (std::size_t i = 0; i < values.size(); ++i) values[i] = m_running[i].load(std::memory_order_relaxed);
        return values;
    }

private:
    bool m_periodic;
    bool m_totals;
    std::array<std::atomic<unsigned>, Count> m_counts{};
    std::array<std::atomic<unsigned>, Count> m_running{};
};

}  // namespace lsp
