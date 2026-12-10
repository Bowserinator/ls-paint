#pragma once

#include <cstdint>
#include <functional>
#include <optional>

#include "drawing/brushes/brush.hpp"
#include "util/types.hpp"

namespace lsp {

// A fixed mix of three numbers, so that whatever is derived from them lands the
// same way on every canvas.
[[nodiscard]] std::uint32_t brush_hash(std::uint32_t a, std::uint32_t b, std::uint32_t c);

// The pixels a tip that mixes in colours looks at while it travels.
class PickupSource {
public:
    virtual ~PickupSource() = default;

    [[nodiscard]] virtual bool contains(int x, int y) const = 0;
    [[nodiscard]] virtual Rgba8 at(int x, int y) const = 0;
};

// Where and how the tip sits for one stamp.
struct Tip {
    float radius = 0;
    float cos_a = 1;
    float sin_a = 0;
    float nib = 1;
    float path = 0;  // distance along the stroke at the tip's centre
    float bristle_width = 1;
    std::uint32_t seed = 0;
    std::uint32_t salt = 0;
};

// Everything a painter needs to lay one stamp of the brush on the canvas.
struct StampPlan {
    Tip tip;
    // The centre the tip is placed on, snapped to the pixel grid the way the
    // tip's size calls for.
    float cx = 0;
    float cy = 0;
    // The colour the tip lays down, before the bristles shade it.
    Rgba8 paint;
    // How far the tip has moved since the last stamp, for the pushing kind.
    Point2f push;
    // The pixels the stamp can reach, inside the canvas.
    RectI area;
};

// Works out where a stroke stamps its tip and in what colour. It decides, and
// whoever paints the stamps carries it out, so every canvas lays down the same
// marks for the same stroke.
class BrushPlanner {
public:
    using Painter = std::function<RectI(const StampPlan&)>;

    BrushPlanner(const Brush& brush, Rgba8 color);

    // The nib this stroke lays down. The plain brush takes its tip and its
    // stamp spacing from the tool options; every other type brings its own.
    [[nodiscard]] static BrushProfile effective_profile(const Brush& brush);

    [[nodiscard]] const Brush& brush() const noexcept { return m_brush; }
    [[nodiscard]] const BrushProfile& profile() const noexcept { return m_profile; }

    // Plans the stamps on the way to `to` on a canvas of `canvas` size and has
    // `paint` lay each one down before the next is planned. Returns the area
    // the painter reports.
    RectI stroke_to(RectI canvas, Point2f to, const PickupSource& pickup, const Painter& paint);

    // Ends the stroke. A stroke that never travelled far enough to show its
    // direction still leaves a mark.
    RectI finish(RectI canvas, const PickupSource& pickup, const Painter& paint);

private:
    void steer(float dx, float dy);
    void pick_up(const PickupSource& canvas, float cx, float cy, float radius);
    [[nodiscard]] StampPlan plan(RectI canvas, Point2f center, float path, const PickupSource& pickup);

    Brush m_brush;
    Rgba8 m_color;
    BrushProfile m_profile;
    std::optional<Point2f> m_last;
    Point2f m_start;
    std::optional<Point2f> m_last_stamp;
    float m_carry = 0.0f;
    float m_path = 0.0f;
    Point2f m_dir{1.0f, 0.0f};
    bool m_oriented = false;
    bool m_dab = false;
    std::uint32_t m_seed = 0;
    std::uint32_t m_stamps = 0;
    Rgba8 m_loaded;
};

}  // namespace lsp
