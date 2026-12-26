#include "engine/cpu/brush_engine.hpp"

#include "drawing/brushes/stroke_rasterizer.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <numbers>
#include <span>

#include "core/limits.hpp"
#include "core/blend_modes.hpp"
#include "core/blur.hpp"
#include "core/warp.hpp"
#include "util/math.hpp"
#include "util/geometry.hpp"

namespace lsp {

namespace {

// A fixed value in 0..1 for each combination of inputs.
float unit_hash(int a, int b, std::uint32_t c) {
    return static_cast<float>(brush_hash(static_cast<std::uint32_t>(a), static_cast<std::uint32_t>(b), c) &
                              0xFFFFu) /
           65535.0f;
}

float smooth_unit(float t) {
    t = std::clamp(t, 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

float lerp(float a, float b, float t) { return a + (b - a) * t; }

// Smoothly varying noise in 0..1 over the plane.
float value_noise(float x, float y, std::uint32_t seed) {
    const float fx = std::floor(x);
    const float fy = std::floor(y);
    const int ix = static_cast<int>(fx);
    const int iy = static_cast<int>(fy);
    const float tx = smooth_unit(x - fx);
    const float ty = smooth_unit(y - fy);
    const float top = lerp(unit_hash(ix, iy, seed), unit_hash(ix + 1, iy, seed), tx);
    const float bottom = lerp(unit_hash(ix, iy + 1, seed), unit_hash(ix + 1, iy + 1, seed), tx);
    return lerp(top, bottom, ty);
}

// The paper's tooth at one pixel: 0 in the pits, 1 on the peaks.
float paper_tooth(int x, int y) {
    const float fx = pixel_center(x);
    const float fy = pixel_center(y);
    const float noise = 0.5f * value_noise(fx / 1.5f, fy / 1.5f, 11u) +
                        0.3f * value_noise(fx / 3.5f, fy / 3.5f, 23u) +
                        0.2f * value_noise(fx / 9.0f, fy / 9.0f, 37u);
    return std::clamp((noise - 0.5f) * 2.2f + 0.5f, 0.0f, 1.0f);
}

// How much paint one bristle carries at a point along the stroke: 1 is full.
float bristle_level(int bristle, float along_stroke, std::uint32_t seed) {
    const auto wave = [&](float scale, std::uint32_t salt) {
        const float position = along_stroke / scale;
        const float cell = std::floor(position);
        const int index = static_cast<int>(cell);
        return lerp(unit_hash(bristle, index, seed ^ salt), unit_hash(bristle, index + 1, seed ^ salt),
                    smooth_unit(position - cell));
    };
    return std::sqrt(0.65f * wave(14.0f, 0x51u) + 0.35f * wave(5.0f, 0xA7u));
}

struct Sample {
    float ink = 0;
    float shade = 0;
};

// How much ink the tip puts on one pixel, `dx` and `dy` from its centre.
Sample ink_at(const BrushProfile& profile, const Tip& tip, float dx, float dy, int x, int y) {
    if (tip.radius <= 0.0f) return {profile.alpha, 0.0f};
    // Distance from the middle, measured along and across the tip so that a
    // slanted chisel nib covers the pixels its angle says it should.
    const float along = dx * tip.cos_a + dy * tip.sin_a;
    const float across = -dx * tip.sin_a + dy * tip.cos_a;
    const float reach_radius = tip.radius + profile.feather;

    float limit = tip.nib;
    int bristle = 0;
    if (profile.follows_stroke) {
        bristle = floor_to_int(along / tip.bristle_width);
        limit *= 1.0f - profile.ragged * unit_hash(bristle, 0, tip.seed);
    }
    const float reach = profile.shape == BrushShape::Square
                            ? std::max(std::abs(along), std::abs(across) / limit) / reach_radius
                            : std::hypot(along, across / limit) / reach_radius;
    if (reach > 1.0f) return {};

    const float solid = std::clamp(profile.coverage, 0.0f, 1.0f);
    const float fade = reach <= solid ? 0.0f : (reach - solid) / (1.0f - solid);

    Sample sample;
    switch (profile.deposit) {
        case Deposit::Smooth: sample.ink = profile.alpha * (1.0f - fade); break;
        case Deposit::Spray: {
            const float chance = profile.density * (1.0f - reach) * (1.0f - reach);
            const bool lands = unit_hash(x, y, tip.salt) < chance;
            sample.ink = lands ? profile.alpha : 0.0f;
            break;
        }
        case Deposit::Waxy: {
            const float tooth = paper_tooth(x, y);
            // A ragged rim: the paper's peaks reach out further than its pits.
            const float rough = reach + (tooth - 0.5f) * 0.3f;
            if (rough > 1.0f) return {};
            const float pressure =
                profile.coverage * (1.0f - 0.45f * rough * rough) - profile.grain * tooth * 0.7f;
            sample.ink = profile.alpha * smooth_unit(pressure / 0.3f);
            break;
        }
        case Deposit::Graphite: {
            const float edge = 0.5f + 0.5f * std::cos(std::numbers::pi_v<float> * fade);
            const float tooth = paper_tooth(x, y);
            sample.ink = profile.alpha * edge * (1.0f - profile.grain * (1.0f - tooth));
            break;
        }
    }

    if (profile.follows_stroke && profile.bristle > 0.0f) {
        const float level = bristle_level(bristle, tip.path - across, tip.seed);
        sample.ink *= 1.0f - profile.bristle * (1.0f - level) * (1.0f - level);
        sample.shade = (level - 0.5f) * profile.tint;
    }
    if (profile.wet_edge > 0.0f) {
        const float rim = smooth_unit((std::abs(along) / reach_radius - 0.7f) / 0.3f);
        sample.ink = std::min(1.0f, sample.ink * (1.0f + profile.wet_edge * rim));
    }
    return sample;
}

Rgba8 shaded(Rgba8 color, float shade) {
    if (shade == 0.0f) return color;
    const auto shift = [&](std::uint8_t value) { return byte_from_unit(unit_from_byte(value) + shade); };
    return Rgba8{shift(color.r), shift(color.g), shift(color.b), color.a};
}

}  // namespace

void BrushEngine::prepare_source() {
    if (m_source_ready) return;
    m_source_ready = true;
    if (!m_source || m_brush.kind != BrushKind::Blur) return;
    const int columns = ceil_div(m_source->width(), kBlurChunkSize);
    const int rows = ceil_div(m_source->height(), kBlurChunkSize);
    m_blurred_columns = columns;
    m_blurred.assign(static_cast<std::size_t>(columns) * static_cast<std::size_t>(rows), PixelBuffer());
}

void BrushEngine::ensure_blurred(RectI area) {
    area = area.intersected(m_source->bounds());
    if (area.empty()) return;
    // A quarter of the size: the blur reaches as far as half the brush, which
    // keeps its effect inside the tip the user can see.
    const int radius = std::max(1, m_brush.size / 4);
    for_each_tile(area, kBlurChunkSize, [&](int column, int row) {
        PixelBuffer& chunk = m_blurred[grid_index(column, row, m_blurred_columns)];
        if (chunk.width() > 0) return;
        chunk = blur::box_twice_region(
            *m_source, radius, {column * kBlurChunkSize, row * kBlurChunkSize, kBlurChunkSize, kBlurChunkSize});
    });
}

std::uint8_t& BrushEngine::coverage_at(int x, int y, int width, int height) {
    const int columns = ceil_div(width, kCoverageChunkSize);
    const int rows = ceil_div(height, kCoverageChunkSize);
    if (columns != m_coverage_columns || rows != m_coverage_rows) {
        m_coverage_columns = columns;
        m_coverage_rows = rows;
        m_coverage.assign(static_cast<std::size_t>(columns) * static_cast<std::size_t>(rows), {});
    }
    std::vector<std::uint8_t>& chunk =
        m_coverage[grid_index(x / kCoverageChunkSize, y / kCoverageChunkSize, columns)];
    if (chunk.empty()) chunk.assign(static_cast<std::size_t>(kCoverageChunkSize) * kCoverageChunkSize, 0);
    return chunk[grid_index(x % kCoverageChunkSize, y % kCoverageChunkSize, kCoverageChunkSize)];
}

const Rgba8& BrushEngine::blurred_at(int x, int y) const {
    return m_blurred[grid_index(x / kBlurChunkSize, y / kBlurChunkSize, m_blurred_columns)].at(
        x % kBlurChunkSize, y % kBlurChunkSize);
}

namespace {

// Reads the pixels of a picture for a tip that picks up colour.
class BufferSource final : public PickupSource {
public:
    BufferSource(const PixelBuffer& pixels, Point2i origin) : m_pixels(pixels), m_origin(origin) {}

    [[nodiscard]] bool contains(int x, int y) const override {
        return m_pixels.contains(x - m_origin.x, y - m_origin.y);
    }
    [[nodiscard]] Rgba8 at(int x, int y) const override {
        return m_pixels.at(x - m_origin.x, y - m_origin.y);
    }

private:
    const PixelBuffer& m_pixels;
    Point2i m_origin;
};

}  // namespace

RectI BrushEngine::stroke_to(PixelBuffer& target, Point2f to) {
    prepare_source();
    const BufferSource pickup(picks_from_source(target) ? *m_source : target, m_paper_origin);
    const RectI canvas{m_paper_origin.x, m_paper_origin.y, target.width(), target.height()};
    return m_planner.stroke_to(canvas, to, pickup,
                               [&](const StampPlan& plan) { return stamp(target, plan); });
}

RectI BrushEngine::finish(PixelBuffer& target) {
    const BufferSource pickup(picks_from_source(target) ? *m_source : target, m_paper_origin);
    const RectI canvas{m_paper_origin.x, m_paper_origin.y, target.width(), target.height()};
    return m_planner.finish(canvas, pickup, [&](const StampPlan& plan) { return stamp(target, plan); });
}

bool BrushEngine::picks_from_source(const PixelBuffer& target) const noexcept {
    return m_source != nullptr && m_source->width() >= target.width() && m_source->height() >= target.height();
}

RectI BrushEngine::stamp(PixelBuffer& target, const StampPlan& plan) {
    const BrushProfile& profile = m_planner.profile();
    const RectI area = plan.area;
    const float cx = plan.cx;
    const float cy = plan.cy;

    const BlendFn blend = blend_fn_for(m_erase ? BlendMode::Erase : profile.blend);
    const bool blur_stamp = m_brush.kind == BrushKind::Blur && !m_blurred.empty() && picks_from_source(target);
    if (blur_stamp)
        ensure_blurred({area.x - m_paper_origin.x, area.y - m_paper_origin.y, area.width, area.height});
    const bool warp_stamp = m_brush.kind == BrushKind::Liquify;

    // The pushing kind carries what is already on the canvas along by the tip's
    // latest step, so it reads from the canvas as it stood before this stamp.
    PixelBuffer before;
    RectI before_area;
    const Point2f push = plan.push;
    if (warp_stamp) {
        const int pad = ceil_to_int(std::max(std::abs(push.x), std::abs(push.y))) + 2;
        before_area = RectI{area.x - m_paper_origin.x - pad, area.y - m_paper_origin.y - pad,
                            area.width + 2 * pad, area.height + 2 * pad}
                          .intersected(target.bounds());
        before = target.copy_region(before_area);
    }

    for (int y = area.y; y < area.bottom(); ++y) {
        const int local_y = y - m_paper_origin.y;
        const std::span<Rgba8> out = target.row(local_y);
        for (int x = area.x; x < area.right(); ++x) {
            const int local_x = x - m_paper_origin.x;
            if (!m_selection.contains(local_x, local_y)) continue;
            if (m_only_over && out[static_cast<std::size_t>(local_x)] != *m_only_over) continue;
            const Sample sample = ink_at(profile, plan.tip, pixel_center(x) - cx, pixel_center(y) - cy, x, y);
            float ink = sample.ink;
            if (ink <= 0.0f) continue;
            Rgba8 color = shaded(plan.paint, sample.shade);
            if (warp_stamp) {
                // Each pixel takes what lay just behind it, less and less near
                // the rim, so the picture follows the tip without being copied.
                out[static_cast<std::size_t>(local_x)] = warp::sample_bilinear(
                    before, pixel_center(local_x - before_area.x) - push.x * ink,
                    pixel_center(local_y - before_area.y) - push.y * ink);
                continue;
            }
            if (blur_stamp) {
                color = blurred_at(local_x, local_y);
            }
            if (profile.flat) {
                // Only the ink beyond what this stroke already put here is added.
                std::uint8_t& laid = coverage_at(local_x, local_y, target.width(), target.height());
                const std::uint8_t wanted = byte_from_unit(ink);
                if (wanted <= laid) continue;
                const float before_ink = unit_from_byte(laid);
                laid = wanted;
                ink = (unit_from_byte(wanted) - before_ink) / (1.0f - before_ink);
            }
            Rgba8& pixel = out[static_cast<std::size_t>(local_x)];
            pixel = ink >= 1.0f && !m_erase ? color : blend(pixel, color, ink);
        }
    }
    return area;
}

namespace {

void rasterize_with_brush_engine(PixelBuffer& target, const Brush& brush, Rgba8 color,
                                 const SelectionMask& clip, Point2i paper_origin,
                                 std::span<const Point2f> points, bool closed) {
    if (points.empty()) return;
    BrushEngine engine(brush, color, clip);
    engine.set_paper_origin(paper_origin);
    for (const Point2f& point : points) (void)engine.stroke_to(target, point);
    if (closed) (void)engine.stroke_to(target, points.front());
    (void)engine.finish(target);
}

struct StrokeRasterizerRegistrar {
    StrokeRasterizerRegistrar() { register_cpu_stroke_rasterizer(); }
};

const StrokeRasterizerRegistrar kRegisterRasterizer;

}  // namespace

void register_cpu_stroke_rasterizer() noexcept {
    set_stroke_rasterizer(&rasterize_with_brush_engine);
}

}  // namespace lsp
