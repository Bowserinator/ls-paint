#include "drawing/brushes/brush_planner.hpp"

#include <algorithm>
#include <cmath>

#include "util/math.hpp"

namespace lsp {

namespace {

// How far a stroke must go before its direction is trusted.
constexpr float kOrientDistance = 3.0f;
// How quickly a tip that mixes in colours from the canvas draws the chosen
// colour back, per pixel of travel.
constexpr float kReloadRate = 0.03f;
// The most that the colours picked up from the canvas can make of what a tip
// lays down; the chosen colour always supplies the rest.
constexpr float kMaxPickupShare = 0.5f;

float lerp(float a, float b, float t) { return a + (b - a) * t; }

Rgba8 mixed(Rgba8 from, Rgba8 to, float amount) {
    const auto channel = [&](std::uint8_t a, std::uint8_t b) {
        return static_cast<std::uint8_t>(std::lround(lerp(static_cast<float>(a), static_cast<float>(b), amount)));
    };
    return Rgba8{channel(from.r, to.r), channel(from.g, to.g), channel(from.b, to.b), from.a};
}

}  // namespace

std::uint32_t brush_hash(std::uint32_t a, std::uint32_t b, std::uint32_t c) {
    std::uint32_t hash = a * 374761393u + b * 668265263u + c * 2246822519u;
    hash = (hash ^ (hash >> 13)) * 1274126177u;
    hash ^= hash >> 16;
    return hash;
}

BrushPlanner::BrushPlanner(const Brush& brush, Rgba8 color)
    : m_brush(brush), m_color(color), m_profile(effective_profile(brush)), m_loaded(color) {}

BrushProfile BrushPlanner::effective_profile(const Brush& brush) {
    BrushProfile profile = brush::profile(brush.kind);
    const float size = static_cast<float>(std::max(1, brush.size));
    switch (brush.kind) {
        case BrushKind::Brush:
            profile.shape = brush.shape;
            profile.spacing = brush.spacing;
            break;
        case BrushKind::Airbrush:
            // The same spray over a wider area lands fewer droplets per pixel.
            profile.density = std::clamp(0.8f * std::pow(10.0f / size, 0.9f), 0.004f, 0.9f);
            break;
        case BrushKind::NaturalPencil: {
            // A fine point is soft and light; only a broad tip lays down a solid core.
            const float breadth = std::clamp((size - 2.0f) / 12.0f, 0.0f, 1.0f);
            profile.alpha *= lerp(0.55f, 1.0f, breadth);
            profile.grain *= lerp(0.4f, 1.0f, breadth);
            profile.coverage *= breadth;
            profile.feather = lerp(0.9f, 0.3f, breadth);
            break;
        }
        default: break;
    }
    if (brush.opacity < 1.0f) {
        profile.alpha *= std::max(brush.opacity, 0.0f);
        // The plain brush would lay its translucent ink again with every stamp
        // and show them; asking for only what is missing keeps the stroke even.
        if (brush.kind == BrushKind::Brush) profile.flat = true;
    }
    return profile;
}

void BrushPlanner::steer(float dx, float dy) {
    const float length = std::hypot(dx, dy);
    if (length <= 0.0f) return;
    const float x = m_dir.x * 0.5f + dx / length * 0.5f;
    const float y = m_dir.y * 0.5f + dy / length * 0.5f;
    const float norm = std::hypot(x, y);
    if (norm > 1e-3f) m_dir = {x / norm, y / norm};
}

RectI BrushPlanner::stroke_to(RectI canvas, Point2f to, const PickupSource& pickup, const Painter& paint) {
    const float step = std::max(1.0f, m_profile.spacing * static_cast<float>(m_brush.size));

    if (!m_last) {
        m_last = to;
        m_start = to;
        m_carry = step;
        m_seed = brush_hash(static_cast<std::uint32_t>(round_to_int(to.x * 7.0f)),
                            static_cast<std::uint32_t>(round_to_int(to.y * 13.0f)), 0x9Eu);
        // A tip that faces the way the stroke goes waits until that is known.
        if (m_profile.follows_stroke) return {};
        return paint(plan(canvas, to, 0.0f, pickup));
    }

    RectI dirty;
    if (m_profile.follows_stroke && !m_oriented) {
        if (distance(m_start, to) < kOrientDistance) return {};
        m_dir = {0.0f, 0.0f};
        steer(to.x - m_start.x, to.y - m_start.y);
        m_oriented = true;
        dirty = paint(plan(canvas, m_start, 0.0f, pickup));
    }

    const Point2f from = *m_last;
    const float dx = to.x - from.x;
    const float dy = to.y - from.y;
    const float length = std::hypot(dx, dy);
    if (length <= 0.0f) return dirty;
    if (m_profile.follows_stroke && length >= 0.5f) steer(dx, dy);

    float travelled = m_carry;
    for (; travelled <= length; travelled += step) {
        const float t = travelled / length;
        const Point2f center{from.x + dx * t, from.y + dy * t};
        dirty = dirty.united(paint(plan(canvas, center, m_path + travelled, pickup)));
    }

    m_carry = travelled - length;
    m_path += length;
    m_last = to;
    return dirty;
}

RectI BrushPlanner::finish(RectI canvas, const PickupSource& pickup, const Painter& paint) {
    if (!m_last || !m_profile.follows_stroke || m_oriented) return {};
    m_oriented = true;
    m_dab = true;
    return paint(plan(canvas, m_start, 0.0f, pickup));
}

void BrushPlanner::pick_up(const PickupSource& canvas, float cx, float cy, float radius) {
    const float step = std::max(1.0f, m_profile.spacing * static_cast<float>(m_brush.size));
    m_loaded = mixed(m_loaded, m_color, 1.0f - std::exp(-kReloadRate * step));
    const float rate = 1.0f - std::exp(-m_profile.pickup * step);
    const float reach = radius * 0.5f;
    const float taps[5][2] = {{0, 0}, {reach, 0}, {-reach, 0}, {0, reach}, {0, -reach}};
    float red = 0.0f;
    float green = 0.0f;
    float blue = 0.0f;
    float weight = 0.0f;
    for (const auto& tap : taps) {
        const int x = floor_to_int(cx + tap[0]);
        const int y = floor_to_int(cy + tap[1]);
        if (!canvas.contains(x, y)) continue;
        const Rgba8 pixel = canvas.at(x, y);
        // Blank paper carries no paint to pick up.
        const int ink = std::max({kChannelMax - pixel.r, kChannelMax - pixel.g, kChannelMax - pixel.b});
        const float alpha = unit_from_byte(pixel.a) * std::clamp(static_cast<float>(ink) / 64.0f, 0.0f, 1.0f);
        red += static_cast<float>(pixel.r) * alpha;
        green += static_cast<float>(pixel.g) * alpha;
        blue += static_cast<float>(pixel.b) * alpha;
        weight += alpha;
    }
    if (weight <= 0.0f) return;
    const float mix = rate * (weight / 5.0f);
    const auto blend_channel = [&](std::uint8_t current, float sum) {
        return static_cast<std::uint8_t>(std::lround(lerp(static_cast<float>(current), sum / weight, mix)));
    };
    m_loaded.r = blend_channel(m_loaded.r, red);
    m_loaded.g = blend_channel(m_loaded.g, green);
    m_loaded.b = blend_channel(m_loaded.b, blue);
}

StampPlan BrushPlanner::plan(RectI canvas, Point2f center, float path, const PickupSource& pickup) {
    const int size = std::max(1, m_brush.size);
    const float radius = static_cast<float>(size) * 0.5f;
    const bool odd = size % 2 == 1;

    StampPlan stamp;
    stamp.cx = odd ? std::floor(center.x) + 0.5f : std::round(center.x);
    stamp.cy = odd ? std::floor(center.y) + 0.5f : std::round(center.y);

    Tip& tip = stamp.tip;
    tip.radius = radius;
    tip.path = path;
    tip.seed = m_seed;
    tip.salt = m_stamps++ ^ m_seed;
    tip.bristle_width = std::clamp(static_cast<float>(size) / 24.0f, 1.0f, 3.0f);
    const bool turning = m_profile.follows_stroke;
    if (turning) {
        // The tip's long axis lies across the direction of travel. A stroke
        // too short to have a direction leaves a square dab.
        tip.cos_a = -m_dir.y;
        tip.sin_a = m_dir.x;
        tip.nib = m_dab ? 1.0f : m_profile.nib_width;
    } else {
        const float radians = radians_from_degrees(m_profile.angle);
        tip.cos_a = std::cos(radians);
        tip.sin_a = std::sin(radians);
        tip.nib = m_profile.nib_width;
    }

    // A slanted or turning tip reaches past the plain size, so its stamp covers
    // more pixels than the size alone would suggest.
    const bool slanted = m_profile.angle != 0.0f || turning;
    const float reach_radius = radius + m_profile.feather;
    const float extent = slanted ? reach_radius * std::hypot(1.0f, tip.nib) : reach_radius;
    const int side = ceil_to_int(2.0f * extent) + 4;
    const int left = floor_to_int(stamp.cx - extent) - 1;
    const int top = floor_to_int(stamp.cy - extent) - 1;
    stamp.area = RectI{left, top, side, side}.intersected(canvas);

    if (m_brush.kind == BrushKind::Liquify) {
        if (m_last_stamp) stamp.push = {center.x - m_last_stamp->x, center.y - m_last_stamp->y};
        m_last_stamp = center;
    }

    if (m_profile.pickup > 0.0f) pick_up(pickup, stamp.cx, stamp.cy, radius);
    stamp.paint = mixed(m_color, m_loaded, kMaxPickupShare);
    return stamp;
}

}  // namespace lsp
