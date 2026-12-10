#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <memory>
#include <vector>

namespace lsp {

// A 0/1 grid over a rectangular region, row-major. Copying one is cheap.
class RegionMask {
public:
    RegionMask() = default;

    // Any non-zero byte counts as set.
    RegionMask(std::vector<std::uint8_t> cells) : m_size(cells.size()) {
        if (std::ranges::all_of(cells, [](std::uint8_t cell) { return cell != 0; })) return;
        m_cells = std::make_shared<const std::vector<std::uint8_t>>(std::move(cells));
    }

    // A grid of `count` cells that are all set.
    [[nodiscard]] static RegionMask filled(std::size_t count) {
        RegionMask mask;
        mask.m_size = count;
        return mask;
    }

    [[nodiscard]] bool empty() const noexcept { return m_size == 0; }
    [[nodiscard]] std::size_t size() const noexcept { return m_size; }
    // Whether every cell is set. False for a grid with no cells.
    [[nodiscard]] bool full() const noexcept { return m_size > 0 && !m_cells; }

    [[nodiscard]] std::uint8_t operator[](std::size_t index) const noexcept {
        return m_cells ? (*m_cells)[index] : std::uint8_t{1};
    }

    // The cells as bytes. `scratch` may be used to hold them.
    [[nodiscard]] const std::vector<std::uint8_t>& cells(std::vector<std::uint8_t>& scratch) const {
        if (m_cells) return *m_cells;
        scratch.assign(m_size, 1);
        return scratch;
    }

    [[nodiscard]] std::vector<std::uint8_t> to_bytes() const {
        return m_cells ? *m_cells : std::vector<std::uint8_t>(m_size, 1);
    }

    // Bytes of memory the grid holds.
    [[nodiscard]] std::size_t memory_bytes() const noexcept { return m_cells ? m_cells->size() : 0; }

    // Bytes of memory the grid holds that none of `others` holds as well.
    [[nodiscard]] std::size_t memory_bytes_beyond(std::initializer_list<const RegionMask*> others) const noexcept {
        if (!m_cells) return 0;
        for (const RegionMask* other : others)
            if (other && other->m_cells == m_cells) return 0;
        return m_cells->size();
    }

    friend bool operator==(const RegionMask& a, const RegionMask& b) {
        if (a.m_size != b.m_size) return false;
        if (a.m_cells == b.m_cells) return true;
        if (!a.m_cells || !b.m_cells) return false;
        return *a.m_cells == *b.m_cells;
    }

private:
    std::size_t m_size = 0;
    std::shared_ptr<const std::vector<std::uint8_t>> m_cells;
};

}  // namespace lsp
