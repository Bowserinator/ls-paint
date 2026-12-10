#pragma once

#include <algorithm>
#include <cstdint>
#include <span>
#include <vector>

#include "util/types.hpp"

namespace lsp {

// Tracks changed canvas regions as a small set of non-trivial rectangles,
// merging overlapping or nearby regions so disjoint edits stay separate.
class DirtyRegions {
public:
    static constexpr std::size_t kMaxRects = 16;

    void add(RectI region) {
        if (region.empty()) return;
        for (;;) {
            bool merged = false;
            for (std::size_t i = 0; i < m_rects.size(); ++i) {
                if (should_merge(m_rects[i], region)) {
                    region = m_rects[i].united(region);
                    m_rects.erase(m_rects.begin() + static_cast<std::ptrdiff_t>(i));
                    merged = true;
                    break;
                }
            }
            if (!merged) break;
        }
        if (m_rects.size() >= kMaxRects) {
            std::size_t best_index = 0;
            std::int64_t best_waste = area(m_rects[0].united(region)) - area(m_rects[0]) - area(region);
            for (std::size_t i = 1; i < m_rects.size(); ++i) {
                const std::int64_t waste = area(m_rects[i].united(region)) - area(m_rects[i]) - area(region);
                if (waste < best_waste) {
                    best_waste = waste;
                    best_index = i;
                }
            }
            m_rects[best_index] = m_rects[best_index].united(region);
            return;
        }
        m_rects.push_back(region);
    }

    void add(std::span<const RectI> regions) {
        for (const RectI& region : regions) add(region);
    }

    [[nodiscard]] bool empty() const noexcept { return m_rects.empty(); }
    [[nodiscard]] std::span<const RectI> rects() const noexcept { return m_rects; }

    [[nodiscard]] RectI bounding_box() const noexcept {
        RectI total;
        for (const RectI& rect : m_rects) total = total.united(rect);
        return total;
    }

    [[nodiscard]] std::vector<RectI> take() {
        std::vector<RectI> result = std::move(m_rects);
        m_rects.clear();
        return result;
    }

    void clear() noexcept { m_rects.clear(); }

private:
    [[nodiscard]] static std::int64_t area(RectI rect) noexcept {
        return rect.empty() ? 0 : static_cast<std::int64_t>(rect.width) * static_cast<std::int64_t>(rect.height);
    }

    [[nodiscard]] static bool touches_or_overlaps(RectI a, RectI b) noexcept {
        return a.x <= b.right() && b.x <= a.right() && a.y <= b.bottom() && b.y <= a.bottom();
    }

    [[nodiscard]] static bool should_merge(RectI a, RectI b) noexcept {
        if (touches_or_overlaps(a, b)) return true;
        const std::int64_t merged_area = area(a.united(b));
        return merged_area <= 2 * (area(a) + area(b));
    }

    std::vector<RectI> m_rects;
};

}  // namespace lsp
