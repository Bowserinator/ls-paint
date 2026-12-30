#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <span>
#include <vector>

#include "util/math.hpp"
#include "util/types.hpp"

namespace lsp {

// The x positions, left to right, where the polygon's edges cross the
// horizontal line at `scan_y`. Pairs of them bound the interior. An edge counts
// from its lower end up to but not including its upper end, so a vertex that
// sits on the line is counted once.
inline void polygon_crossings(std::span<const Point2f> points, float scan_y, std::vector<float>& out) {
    out.clear();
    for (std::size_t i = 0; i < points.size(); ++i) {
        const Point2f& p = points[i];
        const Point2f& q = points[(i + 1) % points.size()];
        if ((p.y <= scan_y) == (q.y <= scan_y)) continue;
        out.push_back(p.x + (scan_y - p.y) / (q.y - p.y) * (q.x - p.x));
    }
    std::ranges::sort(out);
}



// Where the first of the diagonal hatch strokes `step` apart meets the top row
// of `box`. Strokes spaced widely for the box are centred on it, so that some
// still cross it.
[[nodiscard]] inline float first_hatch_x(const RectI& box, float step) {
    const float corner = static_cast<float>(box.x) - static_cast<float>(box.height);
    const float sweep = static_cast<float>(box.width) + static_cast<float>(box.height);
    if (step * 4.0f <= sweep) return corner;
    const float half = sweep / 2.0f;
    return corner + half - step * std::floor(half / step);
}

// Calls `visit(column, row)` for every square of `tile_size` pixels a side that
// `region` touches. The region must lie on the grid.
template <typename VisitFn>
void for_each_tile(const RectI& region, int tile_size, VisitFn visit) {
    if (region.empty()) return;
    for (int row = region.y / tile_size; row <= (region.bottom() - 1) / tile_size; ++row)
        for (int column = region.x / tile_size; column <= (region.right() - 1) / tile_size; ++column)
            visit(column, row);
}


// A mark for each square of `tile_size` pixels a side that tiles a picture of
// `width` by `height` pixels, the squares at the right and bottom edges being
// cut off there.
class TileSet {
public:
    // A set over nothing, which holds no squares.
    TileSet() = default;
    TileSet(int width, int height, int tile_size)
        : m_width(width),
          m_height(height),
          m_tile_size(tile_size),
          m_columns(ceil_div(width, tile_size)),
          m_marked(static_cast<std::size_t>(m_columns) * static_cast<std::size_t>(ceil_div(height, tile_size)), false) {}

    // Whether there are no squares at all.
    [[nodiscard]] bool empty() const noexcept { return m_marked.empty(); }

    [[nodiscard]] bool test(int column, int row) const { return m_marked[index(column, row)]; }

    // Marks a square and returns whether it was unmarked before.
    bool set(int column, int row) {
        const std::size_t at = index(column, row);
        if (m_marked[at]) return false;
        m_marked[at] = true;
        return true;
    }

    void unset(int column, int row) { m_marked[index(column, row)] = false; }

    // The pixels of a square.
    [[nodiscard]] RectI area(int column, int row) const {
        return RectI{column * m_tile_size, row * m_tile_size, m_tile_size, m_tile_size}.intersected(
            {0, 0, m_width, m_height});
    }

    // Calls `visit(column, row)` for every marked square, row by row.
    template <typename VisitFn>
    void for_each_marked(VisitFn visit) const {
        for (std::size_t at = 0; at < m_marked.size(); ++at) {
            if (!m_marked[at]) continue;
            visit(static_cast<int>(at % static_cast<std::size_t>(m_columns)),
                  static_cast<int>(at / static_cast<std::size_t>(m_columns)));
        }
    }

private:
    [[nodiscard]] std::size_t index(int column, int row) const { return grid_index(column, row, m_columns); }

    int m_width = 0;
    int m_height = 0;
    int m_tile_size = 1;
    int m_columns = 0;
    std::vector<bool> m_marked;
};

// `offset` held to the horizontal or vertical, whichever it is closer to.
[[nodiscard]] inline Point2f axis_locked(Point2f offset) {
    if (std::abs(offset.x) >= std::abs(offset.y)) return {offset.x, 0.0f};
    return {0.0f, offset.y};
}

// How far a point is from the nearest point of the segment.
[[nodiscard]] inline float distance_to_segment(Point2f point, Point2f a, Point2f b) {
    const float dx = b.x - a.x;
    const float dy = b.y - a.y;
    const float length_squared = dx * dx + dy * dy;
    float t = 0.0f;
    if (length_squared > 0.0f) t = ((point.x - a.x) * dx + (point.y - a.y) * dy) / length_squared;
    t = std::clamp(t, 0.0f, 1.0f);
    return distance(point, {a.x + t * dx, a.y + t * dy});
}

}  // namespace lsp
