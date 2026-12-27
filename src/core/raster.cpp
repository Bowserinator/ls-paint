#include "core/raster.hpp"

#include <algorithm>
#include <cmath>
#include <vector>

#include "core/blend_modes.hpp"
#include "util/math.hpp"
#include "util/geometry.hpp"

namespace lsp::raster {

namespace {

// An outline is stamped as a square of `size` pixels, so an even thickness
// leans half a pixel off the mathematical edge. That is the same trade mspaint
// makes, and the reason `bounds_*` round outward.
struct Stamp {
    int offset;
    int size;
};

Stamp stamp_for(int thickness) {
    const int size = std::max(1, thickness);
    return {-(size - 1) / 2, size};
}

[[nodiscard]] bool has_clip(Target target) noexcept {
    return target.clip != nullptr && target.clip->active() && !target.clip->empty();
}

void paint_pixel(Target target, int x, int y, Rgba8 color) {
    if (color.a == 0 || !target.allows(x, y)) return;
    Rgba8& dst = target.pixels.at(x - target.origin.x, y - target.origin.y);
    dst = color.a == kChannelMax ? color : blend_fn_for(BlendMode::Normal)(dst, color, 1.0f);
}

void paint_pixel_with_coverage(Target target, int x, int y, Rgba8 color, float coverage) {
    color.a = static_cast<std::uint8_t>(static_cast<float>(color.a) * coverage + 0.5f);
    paint_pixel(target, x, y, color);
}

void paint_span(Target target, int y, int x0, int x1, Rgba8 color) {
    if (color.a == 0) return;
    if (target.sink != nullptr) {
        const RectI area = target.area;
        if (y < area.y || y >= area.bottom()) return;
        const int left = std::max(x0, area.x);
        const int right = std::min(x1, area.right() - 1);
        if (left <= right) target.sink->add_row(y, left, right);
        return;
    }
    const int local_y = y - target.origin.y;
    if (local_y < 0 || local_y >= target.pixels.height()) return;
    const int left = std::max(x0, target.origin.x);
    const int right = std::min(x1, target.origin.x + target.pixels.width() - 1);
    if (left > right) return;

    const std::span<Rgba8> row = target.pixels.row(local_y);
    const bool clipped = has_clip(target);
    const bool opaque = color.a == kChannelMax;
    if (!clipped) {
        const int offset = left - target.origin.x;
        const int count = right - left + 1;
        if (opaque) {
            std::fill_n(row.data() + offset, count, color);
        } else {
            const BlendFn blend = blend_fn_for(BlendMode::Normal);
            for (int i = 0; i < count; ++i) {
                Rgba8& dst = row[static_cast<std::size_t>(offset + i)];
                dst = blend(dst, color, 1.0f);
            }
        }
        return;
    }

    if (opaque) {
        for (int x = left; x <= right; ++x) {
            if (target.clip->contains(x, y)) row[static_cast<std::size_t>(x - target.origin.x)] = color;
        }
    } else {
        const BlendFn blend = blend_fn_for(BlendMode::Normal);
        for (int x = left; x <= right; ++x) {
            if (!target.clip->contains(x, y)) continue;
            Rgba8& dst = row[static_cast<std::size_t>(x - target.origin.x)];
            dst = blend(dst, color, 1.0f);
        }
    }
}

struct Ellipse {
    float cx;
    float cy;
    float rx;
    float ry;
};

Ellipse ellipse_in(RectI box) {
    const float rx = static_cast<float>(box.width) / 2.0f;
    const float ry = static_cast<float>(box.height) / 2.0f;
    return {static_cast<float>(box.x) + rx, static_cast<float>(box.y) + ry, rx, ry};
}

// Whether the pixel center (x, y) lies inside `ellipse` shrunk by `inset` on
// every side.
bool inside_ellipse(const Ellipse& ellipse, float x, float y, float inset) {
    const float rx = ellipse.rx - inset;
    const float ry = ellipse.ry - inset;
    if (rx <= 0.0f || ry <= 0.0f) return false;
    const float dx = (x - ellipse.cx) / rx;
    const float dy = (y - ellipse.cy) / ry;
    return dx * dx + dy * dy <= 1.0f;
}

// `radius` limited to what the corners of `rect` have room for.
float fitted_radius(RectI rect, float radius) {
    return std::min({radius, rect.width / 2.0f, rect.height / 2.0f});
}

// Whether the center of pixel (x, y) lies inside the rounded rectangle.
bool inside_rounded_rect(int x, int y, RectI rect, float radius) {
    if (rect.empty()) return false;
    const float px = pixel_center(x);
    const float py = pixel_center(y);
    // Nearest corner center: the clamped point is the pixel itself on the
    // straight parts of the outline, which are then always inside.
    const float corner_x = std::clamp(px, rect.x + radius, rect.right() - radius);
    const float corner_y = std::clamp(py, rect.y + radius, rect.bottom() - radius);
    const float dx = px - corner_x;
    const float dy = py - corner_y;
    return dx * dx + dy * dy <= radius * radius;
}

// The pixels of one row, left to right. Empty when `first` is past `last`.
struct Run {
    int first = 1;
    int last = 0;

    [[nodiscard]] bool empty() const noexcept { return first > last; }
};

// The run of pixels in a row whose centers satisfy `inside`, which must hold
// on one unbroken run of the row. `guess` is where the run is expected to lie
// and `middle` the x the shape is symmetric about; the result is exact either
// way.
template <typename InsideFn>
Run settle_run(Run guess, float middle, InsideFn inside) {
    int first = guess.first;
    int last = guess.last;
    while (first <= last && !inside(first)) ++first;
    while (last >= first && !inside(last)) --last;
    if (first > last) {
        // A sliver can miss the guess and still hold the pixels beside the middle.
        const int near = floor_to_int(middle - 0.5f);
        if (inside(near)) {
            first = last = near;
        } else if (inside(near + 1)) {
            first = last = near + 1;
        } else {
            return {};
        }
    }
    while (inside(first - 1)) --first;
    while (inside(last + 1)) ++last;
    return {first, last};
}

// Paints the part of `outer` that `inner` leaves free.
void paint_ring_row(Target target, int y, Run outer, Run inner, Rgba8 color) {
    if (outer.empty()) return;
    if (inner.empty()) {
        paint_span(target, y, outer.first, outer.last, color);
        return;
    }
    paint_span(target, y, outer.first, inner.first - 1, color);
    paint_span(target, y, inner.last + 1, outer.last, color);
}

// The rows of `box` the target holds.
Run rows_of(Target target, RectI box) {
    const RectI area = box.intersected(target.bounds());
    return area.empty() ? Run{} : Run{area.y, area.bottom() - 1};
}

Run ellipse_run(const Ellipse& ellipse, int y, float inset) {
    const float rx = ellipse.rx - inset;
    const float ry = ellipse.ry - inset;
    if (rx <= 0.0f || ry <= 0.0f) return {};
    const float dy = (pixel_center(y) - ellipse.cy) / ry;
    const float rest = 1.0f - dy * dy;
    if (rest < 0.0f) return {};
    const float half = rx * std::sqrt(rest);
    return settle_run({ceil_to_int(ellipse.cx - half - 0.5f), floor_to_int(ellipse.cx + half - 0.5f)},
                      ellipse.cx, [&](int x) { return inside_ellipse(ellipse, pixel_center(x), pixel_center(y), inset); });
}

Run rounded_rect_run(RectI rect, float radius, int y) {
    if (rect.empty()) return {};
    const float py = pixel_center(y);
    const float dy = py - std::clamp(py, rect.y + radius, rect.bottom() - radius);
    if (dy * dy > radius * radius) return {};
    const float half = std::sqrt(std::max(0.0f, radius * radius - dy * dy));
    const float left = static_cast<float>(rect.x) + radius - half - 0.5f;
    const float right = static_cast<float>(rect.right()) - radius + half - 0.5f;
    return settle_run({ceil_to_int(left), floor_to_int(right)},
                      static_cast<float>(rect.x) + static_cast<float>(rect.width) / 2.0f,
                      [&](int x) { return inside_rounded_rect(x, y, rect, radius); });
}

// The pixels a line's stamp covers, one run per row. Its cost grows with the
// line's length and the rows asked for, however thick the line is.
class LineSweep {
public:
    LineSweep(Point2f a, Point2f b, int thickness) : m_stamp(stamp_for(thickness)) {
        int x = round_to_int(a.x);
        int y = round_to_int(a.y);
        const int end_x = round_to_int(b.x);
        const int end_y = round_to_int(b.y);
        m_left = std::min(x, end_x);
        m_right = std::max(x, end_x);
        m_top = std::min(y, end_y);
        m_steps.resize(static_cast<std::size_t>(std::max(y, end_y) - m_top) + 1, Run{m_right, m_left});

        const int dx = std::abs(end_x - x);
        const int dy = -std::abs(end_y - y);
        const int step_x = x < end_x ? 1 : -1;
        const int step_y = y < end_y ? 1 : -1;
        int error = dx + dy;
        while (true) {
            Run& step = m_steps[static_cast<std::size_t>(y - m_top)];
            step.first = std::min(step.first, x);
            step.last = std::max(step.last, x);
            if (x == end_x && y == end_y) break;
            const int twice = 2 * error;
            if (twice >= dy) {
                error += dy;
                x += step_x;
            }
            if (twice <= dx) {
                error += dx;
                y += step_y;
            }
        }
    }

    [[nodiscard]] RectI bounds() const noexcept {
        return {m_left + m_stamp.offset, m_top + m_stamp.offset, m_right - m_left + m_stamp.size,
                static_cast<int>(m_steps.size()) - 1 + m_stamp.size};
    }

    [[nodiscard]] Run row(int y) const noexcept {
        // The points of the line whose stamp reaches this row.
        const int reach = y - m_top - m_stamp.offset;
        const int low = std::max(0, reach - m_stamp.size + 1);
        const int high = std::min(static_cast<int>(m_steps.size()) - 1, reach);
        if (low > high) return {};
        // A line only ever heads one way across, so its two ends bound the run.
        const Run& one = m_steps[static_cast<std::size_t>(low)];
        const Run& other = m_steps[static_cast<std::size_t>(high)];
        return {std::min(one.first, other.first) + m_stamp.offset,
                std::max(one.last, other.last) + m_stamp.offset + m_stamp.size - 1};
    }

private:
    Stamp m_stamp;
    int m_left = 0;
    int m_right = 0;
    int m_top = 0;
    std::vector<Run> m_steps;
};

// Paints what the lines cover together, each pixel once.
void paint_sweeps(Target target, std::span<const LineSweep> sweeps, Rgba8 color) {
    if (sweeps.empty()) return;
    RectI box;
    for (const LineSweep& sweep : sweeps) box = box.united(sweep.bounds());
    const Run rows = rows_of(target, box);
    std::vector<Run> runs;
    runs.reserve(sweeps.size());
    for (int y = rows.first; y <= rows.last; ++y) {
        runs.clear();
        for (const LineSweep& sweep : sweeps) {
            const Run run = sweep.row(y);
            if (!run.empty()) runs.push_back(run);
        }
        if (runs.empty()) continue;
        std::sort(runs.begin(), runs.end(), [](const Run& a, const Run& b) { return a.first < b.first; });
        Run joined = runs.front();
        for (const Run& run : runs) {
            if (run.first > joined.last + 1) {
                paint_span(target, y, joined.first, joined.last, color);
                joined = run;
            } else {
                joined.last = std::max(joined.last, run.last);
            }
        }
        paint_span(target, y, joined.first, joined.last, color);
    }
}

}  // namespace

RectI flood_fill(PixelBuffer& pixels, Point2i seed, Rgba8 color, const SelectionMask& clip) {
    if (!pixels.contains(seed.x, seed.y) || !clip.contains(seed.x, seed.y)) return {};

    const Rgba8 target = pixels.at(seed.x, seed.y);
    if (target == color) return {};

    const PixelBuffer& readable = pixels;
    const auto fillable = [&](int x, int y) { return readable.at(x, y) == target && clip.contains(x, y); };

    RectI dirty;
    std::vector<std::pair<int, int>> seeds{{seed.x, seed.y}};
    while (!seeds.empty()) {
        const auto [seed_x, y] = seeds.back();
        seeds.pop_back();
        if (!fillable(seed_x, y)) continue;

        int left = seed_x;
        int right = seed_x;
        while (left > 0 && fillable(left - 1, y)) --left;
        while (right + 1 < pixels.width() && fillable(right + 1, y)) ++right;

        for (int x = left; x <= right; ++x) pixels.at(x, y) = color;
        dirty = dirty.united({left, y, right - left + 1, 1});

        for (const int next_y : {y - 1, y + 1}) {
            if (next_y < 0 || next_y >= pixels.height()) continue;
            bool in_span = false;
            for (int x = left; x <= right; ++x) {
                const bool match = fillable(x, next_y);
                if (match && !in_span) seeds.emplace_back(x, next_y);
                in_span = match;
            }
        }
    }
    return dirty;
}

void RectSink::add_row(int y, int first, int last) {
    if (!m_rects.empty()) {
        RectI& previous = m_rects.back();
        if (previous.bottom() == y && previous.x == first && previous.right() - 1 == last) {
            ++previous.height;
            return;
        }
    }
    m_rects.push_back({first, y, last - first + 1, 1});
}

bool Target::allows(int x, int y) const noexcept {
    if (!bounds().contains(x, y)) return false;
    return clip == nullptr || clip->contains(x, y);
}

void draw_line(Target target, Point2f a, Point2f b, int thickness, Rgba8 color) {
    if (color.a == 0) return;
    const LineSweep sweep(a, b, thickness);
    paint_sweeps(target, {&sweep, 1}, color);
}

void draw_rect_fill(Target target, RectI rect, Rgba8 color) {
    const RectI area = rect.intersected(target.bounds());
    if (area.empty() || color.a == 0) return;
    for (int y = area.y; y < area.bottom(); ++y) paint_span(target, y, area.x, area.right() - 1, color);
}

void draw_rect_outline(Target target, RectI rect, int thickness, Rgba8 color) {
    const int t = std::max(1, thickness);
    if (rect.empty() || color.a == 0) return;
    if (t * 2 >= std::min(rect.width, rect.height)) {
        draw_rect_fill(target, rect, color);
        return;
    }
    draw_rect_fill(target, {rect.x, rect.y, rect.width, t}, color);
    draw_rect_fill(target, {rect.x, rect.bottom() - t, rect.width, t}, color);
    const int middle_height = rect.height - 2 * t;
    if (middle_height > 0) {
        draw_rect_fill(target, {rect.x, rect.y + t, t, middle_height}, color);
        draw_rect_fill(target, {rect.right() - t, rect.y + t, t, middle_height}, color);
    }
}

void draw_rounded_rect_fill(Target target, RectI rect, int radius, Rgba8 color) {
    if (rect.empty() || color.a == 0) return;
    const float r = fitted_radius(rect, static_cast<float>(radius));
    const Run rows = rows_of(target, rect);
    for (int y = rows.first; y <= rows.last; ++y) {
        const Run run = rounded_rect_run(rect, r, y);
        paint_span(target, y, run.first, run.last, color);
    }
}

void draw_rounded_rect_outline(Target target, RectI rect, int radius, int thickness, Rgba8 color) {
    if (rect.empty() || color.a == 0) return;
    const int t = std::max(1, thickness);
    if (t * 2 >= std::min(rect.width, rect.height)) {
        draw_rounded_rect_fill(target, rect, radius, color);
        return;
    }
    // The inner corners share their centers with the outer ones, which keeps the
    // border evenly thick. A border wider than the radius has square inner corners.
    const RectI inner{rect.x + t, rect.y + t, rect.width - 2 * t, rect.height - 2 * t};
    const float outer_radius = fitted_radius(rect, static_cast<float>(radius));
    const float inner_radius = std::max(0.0f, outer_radius - static_cast<float>(t));
    const Run rows = rows_of(target, rect);
    for (int y = rows.first; y <= rows.last; ++y)
        paint_ring_row(target, y, rounded_rect_run(rect, outer_radius, y), rounded_rect_run(inner, inner_radius, y),
                       color);
}

void draw_ellipse_fill(Target target, RectI box, Rgba8 color) {
    if (box.empty() || color.a == 0) return;
    const Ellipse ellipse = ellipse_in(box);
    const Run rows = rows_of(target, box);
    for (int y = rows.first; y <= rows.last; ++y) {
        const Run run = ellipse_run(ellipse, y, 0.0f);
        paint_span(target, y, run.first, run.last, color);
    }
}

void draw_ellipse_outline(Target target, RectI box, int thickness, Rgba8 color) {
    if (box.empty() || color.a == 0) return;
    const float t = static_cast<float>(std::max(1, thickness));
    const Ellipse ellipse = ellipse_in(box);
    const Run rows = rows_of(target, box);
    for (int y = rows.first; y <= rows.last; ++y)
        paint_ring_row(target, y, ellipse_run(ellipse, y, 0.0f), ellipse_run(ellipse, y, t), color);
}

void draw_polyline(Target target, std::span<const Point2f> points, int thickness, Rgba8 color,
                   bool closed) {
    if (points.empty() || color.a == 0) return;
    std::vector<LineSweep> sweeps;
    sweeps.reserve(points.size());
    if (points.size() == 1) sweeps.emplace_back(points[0], points[0], thickness);
    for (std::size_t i = 0; i + 1 < points.size(); ++i) sweeps.emplace_back(points[i], points[i + 1], thickness);
    if (closed && points.size() > 1) sweeps.emplace_back(points.back(), points.front(), thickness);
    paint_sweeps(target, sweeps, color);
}

void draw_polygon_fill(Target target, std::span<const Point2f> points, Rgba8 color) {
    if (points.size() < kMinPolygonPoints || color.a == 0) return;
    const RectI box = bounds_points(points, 0).intersected(target.bounds());
    if (box.empty()) return;
    std::vector<float> crossings;
    for (int y = box.y; y < box.bottom(); ++y) {
        const float scan = pixel_center(y);
        polygon_crossings(points, scan, crossings);
        for (std::size_t i = 0; i + 1 < crossings.size(); i += 2) {
            const int x0 = ceil_to_int(crossings[i] - 0.5f);
            const int x1 = floor_to_int(crossings[i + 1] - 0.5f);
            if (x0 <= x1) paint_span(target, y, x0, x1, color);
        }
    }
}

void draw_glyph(Target target, int x, int y, int width, int height, int stride,
                const std::uint8_t* coverage, Rgba8 color) {
    if (coverage == nullptr || width <= 0 || height <= 0 || color.a == 0) return;
    const RectI clipped = RectI{x, y, width, height}.intersected(target.bounds());
    if (clipped.empty()) return;
    for (int row = clipped.y; row < clipped.bottom(); ++row) {
        const std::uint8_t* line = coverage + static_cast<std::size_t>(row - y) * stride;
        for (int column = clipped.x; column < clipped.right(); ++column) {
            const std::uint8_t alpha = line[column - x];
            if (alpha == 0) continue;
            paint_pixel_with_coverage(target, column, row, color, unit_from_byte(alpha));
        }
    }
}

RectI bounds_rect(RectI rect, int thickness) {
    if (rect.empty()) return {};
    const int grow = std::max(0, thickness) / 2;
    return {rect.x - grow, rect.y - grow, rect.width + 2 * grow, rect.height + 2 * grow};
}

RectI bounds_points(std::span<const Point2f> points, int thickness) {
    if (points.empty()) return {};
    float min_x = points[0].x;
    float min_y = points[0].y;
    float max_x = min_x;
    float max_y = min_y;
    for (const Point2f& point : points) {
        min_x = std::min(min_x, point.x);
        min_y = std::min(min_y, point.y);
        max_x = std::max(max_x, point.x);
        max_y = std::max(max_y, point.y);
    }
    const int left = floor_to_int(min_x);
    const int top = floor_to_int(min_y);
    return bounds_rect({left, top, ceil_to_int(max_x) - left + 1, ceil_to_int(max_y) - top + 1}, thickness);
}

}  // namespace lsp::raster
