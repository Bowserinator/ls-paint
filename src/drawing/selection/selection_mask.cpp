#include "drawing/selection/selection_mask.hpp"

#include <algorithm>
#include <atomic>
#include <limits>

#include "util/math.hpp"
#include "util/geometry.hpp"

namespace lsp {

bool operator==(const SelectionMask& a, const SelectionMask& b) {
    if (a.m_width != b.m_width || a.m_height != b.m_height || a.m_bounds != b.m_bounds) return false;
    if (a.m_mask == b.m_mask) return true;
    if (!a.m_mask || !b.m_mask) return false;
    return *a.m_mask == *b.m_mask;
}

std::uint64_t SelectionMask::next_revision() noexcept {
    static std::atomic<std::uint64_t> last{0};
    return last.fetch_add(1) + 1;
}

std::vector<std::uint8_t>& SelectionMask::writable() {
    m_revision = next_revision();
    if (!m_mask) {
        reset_cells();
    } else if (m_mask.use_count() > 1) {
        m_mask = std::make_shared<std::vector<std::uint8_t>>(*m_mask);
    }
    return *m_mask;
}

void SelectionMask::reset_cells() {
    m_revision = next_revision();
    m_mask = std::make_shared<std::vector<std::uint8_t>>(static_cast<std::size_t>(m_width) * m_height, 0);
}

void SelectionMask::wipe_cells() {
    if (!m_mask || m_mask.use_count() > 1) {
        reset_cells();
    } else {
        m_revision = next_revision();
        for (int y = m_bounds.y; y < m_bounds.bottom(); ++y)
            std::fill_n(m_mask->begin() + static_cast<std::ptrdiff_t>(y) * m_width + m_bounds.x, m_bounds.width, 0);
    }
    m_bounds = {};
}

std::uint8_t& SelectionMask::cell(int x, int y) { return (*m_mask)[grid_index(x, y, m_width)]; }

std::uint8_t SelectionMask::cell(int x, int y) const { return (*m_mask)[grid_index(x, y, m_width)]; }

void SelectionMask::recompute_bounds() {
    int min_x = std::numeric_limits<int>::max();
    int min_y = std::numeric_limits<int>::max();
    int max_x = -1;
    int max_y = -1;

    const SelectionMask& cells = *this;
    for (int y = 0; y < m_height; ++y) {
        for (int x = 0; x < m_width; ++x) {
            if (cells.cell(x, y) == 0) continue;
            min_x = std::min(min_x, x);
            min_y = std::min(min_y, y);
            max_x = std::max(max_x, x);
            max_y = std::max(max_y, y);
        }
    }

    m_bounds = max_x >= min_x ? RectI{min_x, min_y, max_x - min_x + 1, max_y - min_y + 1} : RectI{};
    if (m_bounds.empty()) clear();
}

void SelectionMask::fill_rect(RectI rect) {
    rect = rect.intersected({0, 0, m_width, m_height});
    if (rect.empty()) {
        clear();
        return;
    }
    wipe_cells();
    for (int y = rect.y; y < rect.bottom(); ++y)
        std::fill_n(m_mask->begin() + static_cast<std::ptrdiff_t>(y) * m_width + rect.x, rect.width, 1);
    m_bounds = rect;
}

void SelectionMask::fill_polygon(std::span<const Point2f> points) {
    if (points.size() < kMinPolygonPoints || m_width <= 0 || m_height <= 0) {
        clear();
        return;
    }

    reset_cells();

    float min_y_f = points[0].y;
    float max_y_f = min_y_f;
    for (const Point2f& point : points) {
        min_y_f = std::min(min_y_f, point.y);
        max_y_f = std::max(max_y_f, point.y);
    }
    const int first_y = std::max(0, floor_to_int(min_y_f));
    const int last_y = std::min(m_height, ceil_to_int(max_y_f) + 1);
    int min_x = std::numeric_limits<int>::max();
    int min_y = std::numeric_limits<int>::max();
    int max_x = -1;
    int max_y = -1;
    std::vector<float> crossings;
    for (int y = first_y; y < last_y; ++y) {
        polygon_crossings(points, pixel_center(y), crossings);
        for (std::size_t i = 0; i + 1 < crossings.size(); i += 2) {
            const int left = std::clamp(static_cast<int>(crossings[i]), 0, m_width);
            const int right = std::clamp(static_cast<int>(crossings[i + 1]), 0, m_width);
            if (left >= right) continue;
            std::fill_n(m_mask->begin() + static_cast<std::ptrdiff_t>(y) * m_width + left, right - left, 1);
            min_x = std::min(min_x, left);
            min_y = std::min(min_y, y);
            max_x = std::max(max_x, right - 1);
            max_y = std::max(max_y, y);
        }
    }
    m_bounds = max_x >= min_x ? RectI{min_x, min_y, max_x - min_x + 1, max_y - min_y + 1} : RectI{};
    if (m_bounds.empty()) clear();
}

void SelectionMask::invert() {
    for (std::uint8_t& value : writable()) value = value ? 0 : 1;
    recompute_bounds();
}

void SelectionMask::intersect(const SelectionMask& other) {
    if (!m_mask || !other.m_mask || m_width != other.m_width || m_height != other.m_height) return;
    std::vector<std::uint8_t>& cells = writable();
    for (std::size_t i = 0; i < cells.size(); ++i) cells[i] &= (*other.m_mask)[i];
    recompute_bounds();
}

void SelectionMask::replace_region(RectI region, const std::vector<std::uint8_t>& bytes) {
    if (region.empty() || bytes.size() != static_cast<std::size_t>(region.width) * region.height) return;
    const RectI clipped = region.intersected({0, 0, m_width, m_height});
    if (clipped.empty()) return;
    std::vector<std::uint8_t>& cells = writable();
    for (int y = clipped.y; y < clipped.bottom(); ++y) {
        const auto source = bytes.begin() + static_cast<std::ptrdiff_t>(y - region.y) * region.width +
                            (clipped.x - region.x);
        std::copy_n(source, clipped.width, cells.begin() + static_cast<std::ptrdiff_t>(y) * m_width + clipped.x);
    }
    recompute_bounds();
}

void SelectionMask::assign_region(RectI region, const std::vector<std::uint8_t>& bytes) {
    const RectI clipped = region.intersected({0, 0, m_width, m_height});
    if (region.empty() || clipped.empty() || bytes.size() != static_cast<std::size_t>(region.width) * region.height) {
        clear();
        return;
    }
    wipe_cells();
    int min_x = std::numeric_limits<int>::max();
    int max_x = -1;
    int min_y = -1;
    int max_y = -1;
    for (int y = clipped.y; y < clipped.bottom(); ++y) {
        const auto first = bytes.begin() + static_cast<std::ptrdiff_t>(grid_index(clipped.x - region.x, y - region.y, region.width));
        const auto last = first + clipped.width;
        std::copy(first, last, m_mask->begin() + static_cast<std::ptrdiff_t>(y) * m_width + clipped.x);
        const auto set = std::find_if(first, last, [](std::uint8_t cell) { return cell != 0; });
        if (set == last) continue;
        const auto back = std::find_if(std::make_reverse_iterator(last), std::make_reverse_iterator(set),
                                       [](std::uint8_t cell) { return cell != 0; });
        min_x = std::min(min_x, clipped.x + static_cast<int>(set - first));
        max_x = std::max(max_x, clipped.x + static_cast<int>((back.base() - 1) - first));
        if (min_y < 0) min_y = y;
        max_y = y;
    }
    m_bounds = max_y >= 0 ? RectI{min_x, min_y, max_x - min_x + 1, max_y - min_y + 1} : RectI{};
    if (m_bounds.empty()) clear();
}

std::vector<std::uint8_t> SelectionMask::extract_region(RectI region) const {
    if (region.empty()) return {};
    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(region.width) * region.height, 0);
    const RectI clipped = region.intersected({0, 0, m_width, m_height});
    if (!m_mask || clipped.empty()) return bytes;
    for (int y = clipped.y; y < clipped.bottom(); ++y) {
        const std::span<const std::uint8_t> source = row(y).subspan(static_cast<std::size_t>(clipped.x),
                                                                      static_cast<std::size_t>(clipped.width));
        std::copy(source.begin(), source.end(),
                  bytes.begin() + static_cast<std::ptrdiff_t>(grid_index(clipped.x - region.x, y - region.y, region.width)));
    }
    return bytes;
}

std::span<const std::uint8_t> SelectionMask::row(int y) const noexcept {
    if (!m_mask || y < 0 || y >= m_height) return {};
    return {m_mask->data() + static_cast<std::size_t>(y) * static_cast<std::size_t>(m_width),
            static_cast<std::size_t>(m_width)};
}

}  // namespace lsp
