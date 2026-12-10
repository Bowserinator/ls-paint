#include "drawing/selection/selection_mask.hpp"

#include <algorithm>
#include <atomic>
#include <limits>

#include "util/geometry.hpp"
#include "util/math.hpp"

namespace lsp {

// Collects rows top to bottom. Runs added to a row must come in order; ones
// that touch are joined.
class SelectionMask::RowsBuilder {
public:
    explicit RowsBuilder(int height) { m_rows.starts.reserve(static_cast<std::size_t>(height) + 1); m_rows.starts.push_back(0); }

    void add(int x0, int x1) {
        if (x1 <= x0) return;
        if (m_rows.runs.size() > m_row_start && m_rows.runs.back().x1 >= x0) {
            m_rows.runs.back().x1 = std::max(m_rows.runs.back().x1, x1);
            return;
        }
        m_rows.runs.push_back({x0, x1});
    }

    void end_row() {
        m_row_start = m_rows.runs.size();
        m_rows.starts.push_back(static_cast<std::uint32_t>(m_row_start));
    }

    [[nodiscard]] Rows take() { return std::move(m_rows); }

private:
    Rows m_rows;
    std::size_t m_row_start = 0;
};

bool operator==(const SelectionMask& a, const SelectionMask& b) {
    if (a.m_width != b.m_width || a.m_height != b.m_height || a.m_bounds != b.m_bounds || a.m_kind != b.m_kind)
        return false;
    if (a.m_kind != SelectionMask::Kind::Runs || a.m_rows == b.m_rows) return true;
    return *a.m_rows == *b.m_rows;
}

std::uint64_t SelectionMask::next_revision() noexcept {
    static std::atomic<std::uint64_t> last{0};
    return last.fetch_add(1) + 1;
}

void SelectionMask::clear() {
    m_kind = Kind::None;
    m_rows.reset();
    m_bounds = {};
    m_revision = next_revision();
}

std::size_t SelectionMask::memory_bytes() const noexcept {
    if (m_kind != Kind::Runs) return 0;
    return m_rows->starts.size() * sizeof(std::uint32_t) + m_rows->runs.size() * sizeof(MaskRun);
}

MaskRow SelectionMask::stored_row(int y) const noexcept {
    switch (m_kind) {
        case Kind::None: break;
        case Kind::Rect:
            if (y >= m_bounds.y && y < m_bounds.bottom()) return MaskRow::single({m_bounds.x, m_bounds.right()});
            break;
        case Kind::Runs: {
            const std::uint32_t begin = m_rows->starts[static_cast<std::size_t>(y)];
            const std::uint32_t end = m_rows->starts[static_cast<std::size_t>(y) + 1];
            return MaskRow::of({m_rows->runs.data() + begin, end - begin});
        }
    }
    return MaskRow::of({});
}

MaskRow SelectionMask::row(int y) const noexcept {
    if (m_kind == Kind::None || y < 0 || y >= m_height) return {};
    return stored_row(y);
}

void SelectionMask::adopt(Rows rows) {
    int top = -1;
    int bottom = -1;
    int left = std::numeric_limits<int>::max();
    int right = -1;
    for (int y = 0; y < m_height; ++y) {
        const std::uint32_t begin = rows.starts[static_cast<std::size_t>(y)];
        const std::uint32_t end = rows.starts[static_cast<std::size_t>(y) + 1];
        if (begin == end) continue;
        if (top < 0) top = y;
        bottom = y;
        left = std::min(left, rows.runs[begin].x0);
        right = std::max(right, rows.runs[end - 1].x1);
    }
    if (top < 0) {
        clear();
        return;
    }

    m_bounds = {left, top, right - left, bottom - top + 1};
    bool plain = true;
    for (int y = top; y <= bottom && plain; ++y) {
        const std::uint32_t begin = rows.starts[static_cast<std::size_t>(y)];
        plain = rows.starts[static_cast<std::size_t>(y) + 1] - begin == 1 && rows.runs[begin] == MaskRun{left, right};
    }
    if (plain) {
        m_kind = Kind::Rect;
        m_rows.reset();
    } else {
        m_kind = Kind::Runs;
        m_rows = std::make_shared<const Rows>(std::move(rows));
    }
    m_revision = next_revision();
}

void SelectionMask::fill_rect(RectI rect) {
    rect = rect.intersected({0, 0, m_width, m_height});
    if (rect.empty()) {
        clear();
        return;
    }
    m_kind = Kind::Rect;
    m_rows.reset();
    m_bounds = rect;
    m_revision = next_revision();
}

void SelectionMask::fill_polygon(std::span<const Point2f> points) {
    if (points.size() < kMinPolygonPoints || m_width <= 0 || m_height <= 0) {
        clear();
        return;
    }

    float min_y_f = points[0].y;
    float max_y_f = min_y_f;
    for (const Point2f& point : points) {
        min_y_f = std::min(min_y_f, point.y);
        max_y_f = std::max(max_y_f, point.y);
    }
    const int first_y = std::max(0, floor_to_int(min_y_f));
    const int last_y = std::min(m_height, ceil_to_int(max_y_f) + 1);

    RowsBuilder rows(m_height);
    std::vector<float> crossings;
    for (int y = 0; y < m_height; ++y) {
        if (y >= first_y && y < last_y) {
            polygon_crossings(points, pixel_center(y), crossings);
            for (std::size_t i = 0; i + 1 < crossings.size(); i += 2) {
                const int left = std::clamp(static_cast<int>(crossings[i]), 0, m_width);
                const int right = std::clamp(static_cast<int>(crossings[i + 1]), 0, m_width);
                rows.add(left, right);
            }
        }
        rows.end_row();
    }
    adopt(rows.take());
}

void SelectionMask::invert() {
    if (m_width <= 0 || m_height <= 0) {
        clear();
        return;
    }
    RowsBuilder rows(m_height);
    for (int y = 0; y < m_height; ++y) {
        const MaskRow stored = stored_row(y);
        int next = 0;
        for (const MaskRun& run : stored.runs()) {
            rows.add(next, run.x0);
            next = run.x1;
        }
        rows.add(next, m_width);
        rows.end_row();
    }
    adopt(rows.take());
}

void SelectionMask::intersect(const SelectionMask& other) {
    if (m_kind == Kind::None || other.m_kind == Kind::None || m_width != other.m_width ||
        m_height != other.m_height)
        return;

    const RectI shared = m_bounds.intersected(other.m_bounds);
    if (m_kind == Kind::Rect && other.m_kind == Kind::Rect) {
        fill_rect(shared);
        return;
    }

    RowsBuilder rows(m_height);
    for (int y = 0; y < m_height; ++y) {
        if (y >= shared.y && y < shared.bottom()) {
            const MaskRow mine = stored_row(y);
            const MaskRow theirs = other.stored_row(y);
            const std::span<const MaskRun> a = mine.runs();
            const std::span<const MaskRun> b = theirs.runs();
            std::size_t i = 0;
            std::size_t j = 0;
            while (i < a.size() && j < b.size()) {
                rows.add(std::max(a[i].x0, b[j].x0), std::min(a[i].x1, b[j].x1));
                if (a[i].x1 < b[j].x1) ++i; else ++j;
            }
        }
        rows.end_row();
    }
    adopt(rows.take());
}

// Rows of `region` take their cells from `cell_at`, which is indexed for the
// unclipped region. Rows outside it keep what they held, or are cleared.
template <typename CellAt>
void SelectionMask::write_region(RectI region, const CellAt& cell_at, bool full, bool keep_outside) {
    const RectI clipped = region.intersected({0, 0, m_width, m_height});
    RowsBuilder rows(m_height);
    for (int y = 0; y < m_height; ++y) {
        const bool inside = y >= clipped.y && y < clipped.bottom();
        const MaskRow stored = stored_row(y);
        if (!inside) {
            if (keep_outside)
                for (const MaskRun& run : stored.runs()) rows.add(run.x0, run.x1);
            rows.end_row();
            continue;
        }

        if (keep_outside)
            for (const MaskRun& run : stored.runs()) rows.add(run.x0, std::min(run.x1, clipped.x));
        if (full) {
            rows.add(clipped.x, clipped.right());
        } else {
            const std::size_t base = static_cast<std::size_t>(y - region.y) * static_cast<std::size_t>(region.width);
            int start = -1;
            for (int x = clipped.x; x < clipped.right(); ++x) {
                const bool set = cell_at(base + static_cast<std::size_t>(x - region.x)) != 0;
                if (set && start < 0) start = x;
                if (!set && start >= 0) {
                    rows.add(start, x);
                    start = -1;
                }
            }
            if (start >= 0) rows.add(start, clipped.right());
        }
        if (keep_outside)
            for (const MaskRun& run : stored.runs()) rows.add(std::max(run.x0, clipped.right()), run.x1);
        rows.end_row();
    }
    adopt(rows.take());
}

void SelectionMask::replace_region(RectI region, const RegionMask& cells) {
    if (region.empty() || cells.size() != static_cast<std::size_t>(region.width) * region.height) return;
    if (region.intersected({0, 0, m_width, m_height}).empty()) return;
    write_region(region, [&](std::size_t i) { return cells[i]; }, cells.full(), true);
}

void SelectionMask::replace_region(RectI region, const std::vector<std::uint8_t>& bytes) {
    if (region.empty() || bytes.size() != static_cast<std::size_t>(region.width) * region.height) return;
    if (region.intersected({0, 0, m_width, m_height}).empty()) return;
    write_region(region, [&](std::size_t i) { return bytes[i]; }, false, true);
}

void SelectionMask::assign_region(RectI region, const RegionMask& cells) {
    if (region.empty() || region.intersected({0, 0, m_width, m_height}).empty() ||
        cells.size() != static_cast<std::size_t>(region.width) * region.height) {
        clear();
        return;
    }
    if (cells.full()) {
        fill_rect(region);
        return;
    }
    write_region(region, [&](std::size_t i) { return cells[i]; }, false, false);
}

void SelectionMask::assign_region(RectI region, const std::vector<std::uint8_t>& bytes) {
    if (region.empty() || region.intersected({0, 0, m_width, m_height}).empty() ||
        bytes.size() != static_cast<std::size_t>(region.width) * region.height) {
        clear();
        return;
    }
    write_region(region, [&](std::size_t i) { return bytes[i]; }, false, false);
}

std::vector<std::uint8_t> SelectionMask::extract_region(RectI region) const {
    if (region.empty()) return {};
    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(region.width) * region.height, 0);
    const RectI clipped = region.intersected({0, 0, m_width, m_height});
    if (m_kind == Kind::None || clipped.empty()) return bytes;
    for (int y = clipped.y; y < clipped.bottom(); ++y) {
        std::uint8_t* out = bytes.data() + grid_index(0, y - region.y, region.width) - region.x;
        stored_row(y).for_each_run(clipped.x, clipped.right(),
                                   [&](int begin, int end) { std::fill(out + begin, out + end, std::uint8_t{1}); });
    }
    return bytes;
}

RegionMask SelectionMask::region_mask(RectI region) const {
    if (region.empty()) return {};
    if (m_kind == Kind::Rect && m_bounds.intersected(region) == region)
        return RegionMask::filled(static_cast<std::size_t>(region.width) * static_cast<std::size_t>(region.height));
    return RegionMask(extract_region(region));
}

}  // namespace lsp
