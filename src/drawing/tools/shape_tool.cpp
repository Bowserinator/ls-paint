#include "drawing/tools/shape_tool.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <climits>
#include <cstdio>
#include <cstring>
#include <memory>
#include <numbers>
#include <utility>
#include <vector>

#include "drawing/brushes/stroke_rasterizer.hpp"
#include "core/limits.hpp"
#include "core/blend_modes.hpp"
#include "drawing/history/commands/paint_stroke_command.hpp"
#include "drawing/selection/selection_mask.hpp"
#include "drawing/selection/selection_ops.hpp"
#include "drawing/tools/stroke_recorder.hpp"
#include "drawing/tools/tool_context.hpp"
#include "core/input/keys.hpp"
#include "util/geometry.hpp"
#include "util/math.hpp"
#include "util/diag/telemetry.hpp"

namespace lsp {

namespace {

// The corner of the rounded rectangle and callout kinds.
constexpr float kCornerRadius = kGlyphCornerRadius;
// The callout tail hangs below the body inside the same drag rectangle.
constexpr float kTailHeightRatio = 0.25f;
constexpr float kTailTipRatio = 0.12f;
constexpr float kTailLeftRatio = 0.20f;
constexpr float kTailRightRatio = 0.44f;

// How close a click has to be to the first vertex to close a polygon, to the
// last vertex or click to count as a repeat of it, and how close the last two
// clicks have to be for the second to have left the stray vertex of a double click.
constexpr float kClosePolygonDistance = 8.0f;
constexpr float kRepeatedVertexDistance = 3.0f;
constexpr float kDoubleClickVertexDistance = 12.0f;

// How far, in screen pixels, a press may wander and still count as a click.
constexpr float kClickSlop = 3.0f;

// Textured fills: the brush strokes of a hatch are at least this far apart for
// the crayon, whose gaps show, and this share of the brush size apart for the
// textures that are meant to touch. A stroke shorter than the minimum length
// is not worth stamping.
constexpr float kMinHatchStrokeLength = 0.5f;
// How far either side of a pixel the repair of a solid fill looks for the
// other colour.

int line_thickness(const ShapeOptions& options) {
    return std::max(options.thickness, kMinShapeThickness);
}

// The drag box as the positions of its first and last pixels.
struct BoxEdges {
    float left;
    float top;
    float right;
    float bottom;

    [[nodiscard]] float width() const { return right - left; }
    [[nodiscard]] float height() const { return bottom - top; }
};

BoxEdges edges_of(RectI box) {
    return {static_cast<float>(box.x), static_cast<float>(box.y), static_cast<float>(box.x + box.width - 1),
            static_cast<float>(box.y + box.height - 1)};
}

Point2f point_at(Point2f center, float rx, float ry, float degrees) {
    const float radians = radians_from_degrees(degrees);
    return {center.x + rx * std::cos(radians), center.y + ry * std::sin(radians)};
}

// The unit-square points laid over a drag box, whose far edges are its last
// pixels.
template <std::size_t Count>
std::vector<Point2f> fit_to_box(RectI box, const std::array<Point2f, Count>& unit) {
    const BoxEdges edges = edges_of(box);
    std::vector<Point2f> points;
    points.reserve(unit.size());
    for (const Point2f& corner : unit)
        points.push_back({edges.left + corner.x * edges.width(), edges.top + corner.y * edges.height()});
    return points;
}

// Both arc ends are included; a duplicated point where two arcs meet is
// invisible to strokes and fills.
void append_arc(std::vector<Point2f>& out, Point2f center, float rx, float ry, float from_degrees,
                float to_degrees) {
    const float span = std::abs(to_degrees - from_degrees);
    const int samples = std::max(2, static_cast<int>(span / 6.0f));
    for (int i = 0; i <= samples; ++i) {
        const float t = static_cast<float>(i) / static_cast<float>(samples);
        out.push_back(point_at(center, rx, ry, from_degrees + (to_degrees - from_degrees) * t));
    }
}

Point2f corner_of(RectI box, ShapeId kind, Point2f unit) {
    const BoxEdges e = edges_of(box);
    const float x0 = e.left;
    const float y0 = e.top;
    const float width = e.width();
    const float height = e.height();
    switch (kind) {
        case ShapeId::ArrowLeft: return {x0 + (1.0f - unit.x) * width, y0 + unit.y * height};
        case ShapeId::ArrowUp: return {x0 + unit.y * width, y0 + (1.0f - unit.x) * height};
        case ShapeId::ArrowDown: return {x0 + unit.y * width, y0 + unit.x * height};
        default: return {x0 + unit.x * width, y0 + unit.y * height};
    }
}

std::vector<Point2f> arrow_points(RectI box, ShapeId kind) {
    // Shaft along the middle, head a fixed share of the arrow's length.
    constexpr float kShaftHalf = 0.28f;
    constexpr float kHeadLength = 0.40f;
    const std::array<Point2f, 7> unit{Point2f{0.0f, 0.5f - kShaftHalf},
                                      Point2f{1.0f - kHeadLength, 0.5f - kShaftHalf},
                                      Point2f{1.0f - kHeadLength, 0.0f},
                                      Point2f{1.0f, 0.5f},
                                      Point2f{1.0f - kHeadLength, 1.0f},
                                      Point2f{1.0f - kHeadLength, 0.5f + kShaftHalf},
                                      Point2f{0.0f, 0.5f + kShaftHalf}};
    std::vector<Point2f> points;
    points.reserve(unit.size());
    for (const Point2f& corner : unit) points.push_back(corner_of(box, kind, corner));
    return points;
}

std::vector<Point2f> regular_polygon(Point2f center, float rx, float ry, int sides,
                                     float start_degrees) {
    std::vector<Point2f> points;
    points.reserve(static_cast<std::size_t>(sides));
    for (int i = 0; i < sides; ++i)
        points.push_back(point_at(center, rx, ry,
                                  start_degrees + static_cast<float>(i) * kFullTurnDegrees /
                                                      static_cast<float>(sides)));
    return points;
}

std::vector<Point2f> star_points(Point2f center, float rx, float ry, int spikes,
                                 float inner_ratio) {
    std::vector<Point2f> points;
    points.reserve(static_cast<std::size_t>(spikes) * 2);
    for (int i = 0; i < spikes * 2; ++i) {
        const float radius = i % 2 == 0 ? 1.0f : inner_ratio;
        points.push_back(point_at(center, rx * radius, ry * radius,
                                  -kQuarterTurnDegrees + static_cast<float>(i) * kHalfTurnDegrees /
                                               static_cast<float>(spikes)));
    }
    return points;
}

std::vector<Point2f> ellipse_points(RectI box) {
    std::vector<Point2f> points;
    append_arc(points, {box.x + box.width / 2.0f, box.y + box.height / 2.0f},
               (box.width - 1) / 2.0f, (box.height - 1) / 2.0f, 0.0f, kFullTurnDegrees);
    return points;
}

// The quadratic Bezier from `a` to `b` bent towards `control`.
std::vector<Point2f> curve_points(Point2f a, Point2f control, Point2f b) {
    constexpr int kSamples = 24;
    std::vector<Point2f> points;
    points.reserve(kSamples + 1);
    for (int i = 0; i <= kSamples; ++i) {
        const float t = static_cast<float>(i) / static_cast<float>(kSamples);
        const float inverse = 1.0f - t;
        points.push_back({inverse * inverse * a.x + 2.0f * inverse * t * control.x + t * t * b.x,
                          inverse * inverse * a.y + 2.0f * inverse * t * control.y + t * t * b.y});
    }
    return points;
}

// Where a curve between `a` and `b` bends when nothing says otherwise: out to
// the side of the drag by a quarter of its length.
Point2f default_bend(Point2f a, Point2f b) {
    constexpr float kBow = 0.25f;
    const float dx = b.x - a.x;
    const float dy = b.y - a.y;
    const Point2f middle = midpoint(a, b);
    return {middle.x - dy * kBow, middle.y + dx * kBow};
}

std::vector<Point2f> rounded_box_points(RectI box, float radius) {
    const auto [x0, y0, x1, y1] = edges_of(box);
    const float r = std::clamp(radius, 0.0f, std::min(x1 - x0, y1 - y0) / 2.0f);
    if (r <= 0.0f) return {{x0, y0}, {x1, y0}, {x1, y1}, {x0, y1}};
    std::vector<Point2f> points;
    points.push_back({x0 + r, y0});
    points.push_back({x1 - r, y0});
    append_arc(points, {x1 - r, y0 + r}, r, r, kThreeQuarterTurnDegrees, kFullTurnDegrees);
    points.push_back({x1, y1 - r});
    append_arc(points, {x1 - r, y1 - r}, r, r, 0.0f, kQuarterTurnDegrees);
    points.push_back({x0 + r, y1});
    append_arc(points, {x0 + r, y1 - r}, r, r, kQuarterTurnDegrees, kHalfTurnDegrees);
    points.push_back({x0, y0 + r});
    append_arc(points, {x0 + r, y0 + r}, r, r, kHalfTurnDegrees, kThreeQuarterTurnDegrees);
    return points;
}

// Body rectangle of a callout, with the tail below it still inside the drag box.
RectI callout_body(RectI box) {
    const float tail = std::max(4.0f, (box.height - 1) * kTailHeightRatio);
    const int body_height = std::max(1, box.height - round_to_int(tail));
    return {box.x, box.y, box.width, body_height};
}

std::vector<Point2f> callout_rounded_points(RectI box) {
    const RectI body = callout_body(box);
    const auto [x0, y0, x1, y1] = edges_of(body);
    const float r = std::clamp(kCornerRadius, 0.0f, std::min(x1 - x0, y1 - y0) / 2.0f);
    const float width = static_cast<float>(box.width - 1);
    const float tip_x = x0 + kTailTipRatio * width;
    const float left_x = std::clamp(x0 + kTailLeftRatio * width, x0 + r, x1 - r);
    const float right_x = std::clamp(x0 + kTailRightRatio * width, left_x, x1 - r);
    std::vector<Point2f> points;
    points.push_back({x1 - r, y1});
    points.push_back({right_x, y1});
    points.push_back({tip_x, static_cast<float>(box.y + box.height - 1)});
    points.push_back({left_x, y1});
    append_arc(points, {x0 + r, y1 - r}, r, r, kQuarterTurnDegrees, kHalfTurnDegrees);
    points.push_back({x0, y0 + r});
    append_arc(points, {x0 + r, y0 + r}, r, r, kHalfTurnDegrees, kThreeQuarterTurnDegrees);
    points.push_back({x1 - r, y0});
    append_arc(points, {x1 - r, y0 + r}, r, r, kThreeQuarterTurnDegrees, kFullTurnDegrees);
    points.push_back({x1, y1 - r});
    append_arc(points, {x1 - r, y1 - r}, r, r, 0.0f, kQuarterTurnDegrees);
    return points;
}

std::vector<Point2f> callout_oval_points(RectI box) {
    const RectI body = callout_body(box);
    const Point2f center{body.x + body.width / 2.0f, body.y + body.height / 2.0f};
    std::vector<Point2f> points;
    append_arc(points, center, (body.width - 1) / 2.0f, (body.height - 1) / 2.0f, 160.0f, 470.0f);
    points.push_back({box.x + kTailTipRatio * static_cast<float>(box.width - 1),
                      static_cast<float>(box.y + box.height - 1)});
    return points;
}

std::vector<Point2f> callout_cloud_points(RectI box) {
    // Radius modulated by a fixed angular frequency: the bumps stay in the same
    // place on every call, so a partially swept outline still matches.
    constexpr int kBumps = 9;
    constexpr float kBumpDepth = 0.085f;
    const RectI body = callout_body(box);
    const Point2f center{body.x + body.width / 2.0f, body.y + body.height / 2.0f};
    const float rx = (body.width - 1) / 2.0f;
    const float ry = (body.height - 1) / 2.0f;
    std::vector<Point2f> points;
    for (float angle = 160.0f; angle <= 470.0f; angle += 3.0f) {
        const float bump = 1.0f + kBumpDepth * std::cos(kBumps * radians_from_degrees(angle));
        points.push_back(point_at(center, rx * bump, ry * bump, angle));
    }
    points.push_back({box.x + kTailTipRatio * static_cast<float>(box.width - 1),
                      static_cast<float>(box.y + box.height - 1)});
    return points;
}

std::vector<Point2f> heart_points(RectI box) {
    constexpr int kSamples = 64;
    std::vector<Point2f> points;
    points.reserve(kSamples);
    for (int i = 0; i < kSamples; ++i) {
        const float t = 2.0f * std::numbers::pi_v<float> * static_cast<float>(i) /
                        static_cast<float>(kSamples);
        const float sine = std::sin(t);
        points.push_back({16.0f * sine * sine * sine,
                          13.0f * std::cos(t) - 5.0f * std::cos(2.0f * t) -
                              2.0f * std::cos(3.0f * t) - std::cos(4.0f * t)});
    }
    // The curve is wider than it is tall, so it is fitted into the box with one
    // uniform scale and centred in whichever direction has room to spare.
    float min_x = points.front().x;
    float max_x = min_x;
    float min_y = points.front().y;
    float max_y = min_y;
    for (const Point2f& point : points) {
        min_x = std::min(min_x, point.x);
        max_x = std::max(max_x, point.x);
        min_y = std::min(min_y, point.y);
        max_y = std::max(max_y, point.y);
    }
    const BoxEdges edges = edges_of(box);
    const float width = edges.width();
    const float height = edges.height();
    const float scale = std::min(width / (max_x - min_x), height / (max_y - min_y));
    const float offset_x = static_cast<float>(box.x) + (width - (max_x - min_x) * scale) / 2.0f;
    const float offset_y = static_cast<float>(box.y) + (height - (max_y - min_y) * scale) / 2.0f;
    for (Point2f& point : points) {
        const float curve_y = point.y;
        point.x = offset_x + (point.x - min_x) * scale;
        point.y = offset_y + (max_y - curve_y) * scale;
    }
    return points;
}

std::vector<Point2f> lightning_points(RectI box) {
    // A bolt: down the left half to the waist, on to the tip, then back up the
    // right half. The loop never crosses itself, so its interior fills solid.
    const std::array<Point2f, 6> unit{Point2f{0.62f, 0.0f}, Point2f{0.20f, 0.52f},
                                      Point2f{0.42f, 0.52f}, Point2f{0.30f, 1.0f},
                                      Point2f{0.80f, 0.44f}, Point2f{0.56f, 0.44f}};
    return fit_to_box(box, unit);
}

std::vector<Point2f> polygon_glyph(RectI box) {
    const std::array<Point2f, 5> unit{Point2f{0.05f, 0.95f}, Point2f{0.05f, 0.35f},
                                      Point2f{0.45f, 0.05f}, Point2f{0.95f, 0.45f},
                                      Point2f{0.85f, 0.95f}};
    return fit_to_box(box, unit);
}

// The middle of a drag box's pixels, which the outline of every closed kind is
// laid out around.
Point2f middle_of(RectI box) {
    return {static_cast<float>(box.x) + static_cast<float>(box.width - 1) / 2.0f,
            static_cast<float>(box.y) + static_cast<float>(box.height - 1) / 2.0f};
}

// The outline turned about the middle of the drag box.
std::vector<Point2f> turned_outline(ShapeId kind, Point2f a, Point2f b,
                                    std::span<const Point2f> polygon, float rotation,
                                    float corner_radius = kGlyphCornerRadius) {
    std::vector<Point2f> points = shape::outline(kind, a, b, polygon, corner_radius);
    if (rotation == 0.0f || !shape::is_closed(kind)) return points;
    const RectI box = shape::normalized_rect(a, b);
    for (Point2f& point : points) point = shape::turned_about_middle(box, point, rotation);
    return points;
}

RectI shape_bounds(ShapeId kind, Point2f a, Point2f b, std::span<const Point2f> polygon,
                   int thickness, float rotation = 0.0f) {
    if (rotation == 0.0f) {
        switch (kind) {
            case ShapeId::Rectangle:
            case ShapeId::Oval:
            case ShapeId::RoundedRect:
                return raster::bounds_rect(shape::normalized_rect(a, b), thickness);
            default: break;
        }
    }
    return raster::bounds_points(turned_outline(kind, a, b, polygon, rotation), thickness);
}

// The undo tiles a solid line paints in.
std::vector<RectI> collect_line_tiles(Point2f a, Point2f b, int thickness, RectI bounds) {
    PixelBuffer none;
    raster::RectSink sink;
    raster::draw_line(raster::Target{none, nullptr, {0, 0}, &sink, bounds}, a, b, thickness, kWhite);

    const int columns = ceil_div(bounds.width, kUndoTileSize);
    const int rows = ceil_div(bounds.height, kUndoTileSize);
    std::vector<std::uint8_t> seen(static_cast<std::size_t>(columns) * static_cast<std::size_t>(rows), 0);
    std::vector<RectI> tiles;
    for (const RectI& hit : sink.take()) {
        const int c0 = hit.x / kUndoTileSize;
        const int c1 = (hit.right() - 1) / kUndoTileSize;
        const int r0 = hit.y / kUndoTileSize;
        const int r1 = (hit.bottom() - 1) / kUndoTileSize;
        for (int r = r0; r <= r1; ++r) {
            for (int c = c0; c <= c1; ++c) {
                const std::size_t idx = grid_index(c, r, columns);
                if (seen[idx]) continue;
                seen[idx] = 1;
                tiles.push_back(RectI{c * kUndoTileSize, r * kUndoTileSize, kUndoTileSize, kUndoTileSize}
                                    .intersected(bounds));
            }
        }
    }
    return tiles;
}

void write_delta_tiles(PixelStorePort& backend, const PixelDelta& delta) {
    std::vector<RectI> areas;
    std::vector<PixelBuffer> tiles;
    delta.for_each_tile(false, [&](RectI area, const PixelBuffer& tile) {
        areas.push_back(area);
        tiles.push_back(tile);
    });
    backend.write_regions(areas, tiles);
}

// Writes the change to the canvas and records it as one history entry.
void push_delta(ToolContext& context, PixelDelta delta) {
    if (delta.empty()) return;
    write_delta_tiles(context.document.pixels(), delta);
    context.history.push(std::make_unique<PaintStrokeCommand>(std::move(delta)));
}

// The squares of `sheet`, `size` pixels a side, that hold anything painted. A
// row that still shares its pixels with `blank` has not been touched.
std::vector<RectI> painted_squares(const PixelBuffer& sheet, const PixelBuffer& blank, int size) {
    std::vector<RectI> squares;
    if (sheet.width() <= 0 || sheet.height() <= 0) return squares;
    std::vector<std::uint8_t> untouched(static_cast<std::size_t>(sheet.height()));
    for (int y = 0; y < sheet.height(); ++y)
        untouched[static_cast<std::size_t>(y)] = sheet.row_shared_with(blank, y) ? 1 : 0;
    const std::vector<Rgba8> empty(static_cast<std::size_t>(size), kTransparent);
    for (int top = 0; top < sheet.height(); top += size) {
        const int bottom = std::min(top + size, sheet.height());
        for (int left = 0; left < sheet.width(); left += size) {
            const int width = std::min(size, sheet.width() - left);
            bool painted = false;
            for (int y = top; y < bottom && !painted; ++y) {
                if (untouched[static_cast<std::size_t>(y)] != 0) continue;
                const std::span<const Rgba8> row = sheet.row(y);
                painted = std::memcmp(row.data() + left, empty.data(), static_cast<std::size_t>(width) * sizeof(Rgba8)) != 0;
            }
            if (painted) squares.push_back({left, top, width, bottom - top});
        }
    }
    return squares;
}

bool is_flat(const ShapeOptions& options) {
    const auto flat = [](ShapeTexture texture) { return texture == ShapeTexture::None || texture == ShapeTexture::Solid; };
    return flat(options.outline) && flat(options.fill);
}

// Paints a shape on a clear sheet and lays it over only the squares of the
// canvas it touches, at the shape's opacity.
void commit_flat_shape(ToolContext& context, ShapeId kind, Point2f a, Point2f b,
                       std::span<const Point2f> polygon, const ShapePaint& paint, RectI written,
                       float rotation) {
    PixelBuffer sheet(written.width, written.height, kTransparent);
    const PixelBuffer blank = sheet;
    {
        const Scoped raster(context.document.telemetry(), Step::ShapeRaster);
        rasterize_shape(raster::Target{sheet, &context.document.selection(), {written.x, written.y}}, kind, a, b,
                        polygon, paint.options, paint.outline, paint.fill, rotation);
    }
    const std::vector<RectI> squares = painted_squares(sheet, blank, kUndoTileSize);
    if (squares.empty()) return;
    std::vector<RectI> areas;
    areas.reserve(squares.size());
    for (const RectI& square : squares) areas.push_back(square.moved({written.x, written.y}));

    std::vector<PixelBuffer> before = context.document.pixels().read_regions(areas);
    std::vector<PixelBuffer> after = before;
    const BlendFn blend = blend_fn_for(BlendMode::Normal);
    const float opacity = paint.options.opacity;
    for (std::size_t i = 0; i < squares.size() && i < after.size(); ++i) {
        if (after[i].width() != squares[i].width || after[i].height() != squares[i].height) continue;
        for (int y = 0; y < squares[i].height; ++y) {
            const std::span<const Rgba8> source = sheet.row(squares[i].y + y);
            const std::span<Rgba8> target = after[i].row(y);
            for (int x = 0; x < squares[i].width; ++x) {
                const Rgba8 ink = source[static_cast<std::size_t>(squares[i].x + x)];
                if (ink.a == 0) continue;
                Rgba8& pixel = target[static_cast<std::size_t>(x)];
                pixel = ink.a == kChannelMax && opacity >= 1.0f ? ink : blend(pixel, ink, opacity);
            }
        }
    }
    push_delta(context, PixelDelta::from_tiles(areas, std::move(before), std::move(after)));
}

bool commit_on_card(ToolContext& context, ShapeId kind, Point2f a, Point2f b, std::span<const Point2f> polygon,
                    const ShapePaint& paint, float rotation);

// Paints the finished shape into the canvas as one history entry.
void commit_shape(ToolContext& context, ShapeId kind, Point2f a, Point2f b,
                  std::span<const Point2f> polygon, const ShapePaint& paint, float rotation = 0.0f) {
    const int thickness = line_thickness(paint.options);
    const RectI region = shape_bounds(kind, a, b, polygon, thickness, rotation)
                             .intersected(context.document.bounds());
    if (region.empty()) return;

    const Scoped timed(context.document.telemetry(), Step::ShapeCommit);
    const int reach = 2 * thickness + 2;
    const RectI written = region.grown(reach).intersected(context.document.bounds());
    if (written.empty()) return;

    if (commit_on_card(context, kind, a, b, polygon, paint, rotation)) return;
    // A translucent shape is laid over as a whole, so its parts do not show
    // through one another.
    if (paint.options.opacity < 1.0f) {
        commit_flat_shape(context, kind, a, b, polygon, paint, written, rotation);
        return;
    }

    if (kind == ShapeId::Line) {
        if (paint.options.outline == ShapeTexture::None) return;
        if (paint.options.outline == ShapeTexture::Solid) {
            std::vector<RectI> line_tiles = collect_line_tiles(a, b, thickness, context.document.bounds());
            long long tile_pixels = 0;
            for (const RectI& tile : line_tiles) tile_pixels += static_cast<long long>(tile.width) * tile.height;
            if (!line_tiles.empty() &&
                tile_pixels * 2 < static_cast<long long>(written.width) * written.height) {
                std::vector<PixelBuffer> before = context.document.pixels().read_regions(line_tiles);
                std::vector<PixelBuffer> after = before;
                {
                    const Scoped raster(context.document.telemetry(), Step::ShapeRaster);
                    for (std::size_t i = 0; i < line_tiles.size(); ++i) {
                        if (after[i].width() != line_tiles[i].width || after[i].height() != line_tiles[i].height)
                            continue;
                        raster::draw_line(
                            raster::Target{after[i], &context.document.selection(), {line_tiles[i].x, line_tiles[i].y}},
                            a, b, thickness, paint.outline);
                    }
                }
                push_delta(context, PixelDelta::from_tiles(line_tiles, std::move(before), std::move(after)));
                return;
            }
        }
    }

    if (is_flat(paint.options)) {
        commit_flat_shape(context, kind, a, b, polygon, paint, written, rotation);
        return;
    }

    PixelBuffer before = context.document.pixels().read_region(written);
    if (before.width() != written.width || before.height() != written.height) return;
    PixelBuffer pixels = before;
    {
        const Scoped raster(context.document.telemetry(), Step::ShapeRaster);
        rasterize_shape(raster::Target{pixels, &context.document.selection(), {written.x, written.y}}, kind, a, b,
                        polygon, paint.options, paint.outline, paint.fill, rotation);
    }
    push_delta(context, PixelDelta::between_region(before, pixels, {written.x, written.y}));
}

// Whether pixels of the two colours lie within kGapRepairReach of a pixel in one
// direction.
struct Neighbours {
    bool fill = false;
    bool outline = false;

    void note(Rgba8 pixel, Rgba8 fill_color, Rgba8 outline_color) {
        fill = fill || pixel == fill_color;
        outline = outline || pixel == outline_color;
    }
};

// How far left and right, row by row, a polygon's stroke or fill can reach once
// the stroke is `pad` pixels thick. Rows the polygon cannot reach are left empty.
struct RowReach {
    std::vector<int> left;
    std::vector<int> right;
};

RowReach row_reach(std::span<const Point2f> points, RectI area, int pad) {
    const auto rows = static_cast<std::size_t>(area.height);
    RowReach reach{std::vector<int>(rows, INT_MAX), std::vector<int>(rows, INT_MIN)};
    const auto note = [&](int y, float from, float to) {
        const int row = y - area.y;
        if (row < 0 || row >= area.height) return;
        const auto index = static_cast<std::size_t>(row);
        reach.left[index] = std::min(reach.left[index], floor_to_int(std::min(from, to)));
        reach.right[index] = std::max(reach.right[index], ceil_to_int(std::max(from, to)));
    };
    for (std::size_t i = 0; i < points.size(); ++i) {
        const Point2f p = points[i];
        const Point2f q = points[(i + 1) % points.size()];
        const float top = std::min(p.y, q.y);
        const float bottom = std::max(p.y, q.y);
        const auto x_at = [&](float y) {
            return q.y == p.y ? p.x : p.x + (y - p.y) / (q.y - p.y) * (q.x - p.x);
        };
        for (int y = floor_to_int(top) - 1; y <= ceil_to_int(bottom) + 1; ++y) {
            // The stroke can put the edge a row above or below.
            const float from = std::clamp(static_cast<float>(y) - 1.0f, top, bottom);
            const float to = std::clamp(static_cast<float>(y) + 2.0f, top, bottom);
            if (static_cast<float>(y) + 2.0f < top || static_cast<float>(y) - 1.0f > bottom) continue;
            note(y, x_at(from), x_at(to));
        }
    }
    RowReach padded{std::vector<int>(rows, INT_MAX), std::vector<int>(rows, INT_MIN)};
    for (int row = 0; row < area.height; ++row) {
        const auto index = static_cast<std::size_t>(row);
        for (int near = std::max(0, row - pad); near <= std::min(area.height - 1, row + pad); ++near) {
            const auto other = static_cast<std::size_t>(near);
            if (reach.left[other] == INT_MAX) continue;
            padded.left[index] = std::min(padded.left[index], reach.left[other] - pad);
            padded.right[index] = std::max(padded.right[index], reach.right[other] + pad);
        }
    }
    return padded;
}

// Where the gaps between a polygon's fill and its outline, `thickness` thick,
// can lie.
RectI repair_area(std::span<const Point2f> points, int thickness, RectI limit) {
    RectI area;
    for (const Point2f& point : points)
        area = area.united(RectI{floor_to_int(point.x), floor_to_int(point.y), 1, 1});
    return area.grown(thickness + 1).intersected(limit);
}

// The stroke follows the pixel grid, so along a diagonal edge it can leave a
// one-pixel line of background between itself and the fill. Repaint such a
// pixel with the fill colour: only a pixel that has the fill colour on one side
// of it and the stroke colour on the other is repainted, so the repair cannot
// reach outside the band between the two.
void bridge_fill_to_outline(raster::Target target, std::span<const Point2f> points, int thickness,
                            Rgba8 fill_color, Rgba8 outline_color) {
    const RectI area = repair_area(points, thickness, target.bounds());
    if (area.empty()) return;
    const int pad = thickness + 1;

    const RowReach reach = row_reach(points, area, pad + kGapRepairReach);
    const PixelBuffer& pixels = target.pixels;
    constexpr int kRows = 2 * kGapRepairReach + 1;
    std::array<std::span<const Rgba8>, kRows> rows;
    std::vector<std::pair<int, int>> bridges;
    for (int y = area.y; y < area.bottom(); ++y) {
        const auto index = static_cast<std::size_t>(y - area.y);
        const int from = std::max(area.x, reach.left[index]);
        const int to = std::min(area.right() - 1, reach.right[index]);
        if (from > to) continue;
        for (int k = 0; k < kRows; ++k) {
            const int row = y + k - kGapRepairReach;
            rows[static_cast<std::size_t>(k)] =
                row >= area.y && row < area.bottom() ? pixels.row(row - target.origin.y) : std::span<const Rgba8>();
        }
        const std::span<const Rgba8> here_row = rows[kGapRepairReach];
        for (int x = from; x <= to; ++x) {
            const std::size_t at = static_cast<std::size_t>(x - target.origin.x);
            const Rgba8 here = here_row[at];
            if (here == fill_color || here == outline_color) continue;
            Neighbours left;
            Neighbours right;
            Neighbours up;
            Neighbours down;
            for (int distance = 1; distance <= kGapRepairReach; ++distance) {
                if (x - distance >= area.x) left.note(here_row[at - static_cast<std::size_t>(distance)], fill_color, outline_color);
                if (x + distance < area.right()) right.note(here_row[at + static_cast<std::size_t>(distance)], fill_color, outline_color);
                const auto above = rows[static_cast<std::size_t>(kGapRepairReach - distance)];
                const auto below = rows[static_cast<std::size_t>(kGapRepairReach + distance)];
                if (!above.empty()) up.note(above[at], fill_color, outline_color);
                if (!below.empty()) down.note(below[at], fill_color, outline_color);
            }
            const bool sideways = (left.fill && right.outline) || (left.outline && right.fill);
            const bool upright = (up.fill && down.outline) || (up.outline && down.fill);
            if ((sideways || upright) && target.allows(x, y)) bridges.emplace_back(x, y);
        }
    }
    for (const auto& [x, y] : bridges) target.pixels.at(x - target.origin.x, y - target.origin.y) = fill_color;
}

BrushKind texture_brush_kind(ShapeTexture texture) {
    switch (texture) {
        case ShapeTexture::Marker: return BrushKind::Marker;
        case ShapeTexture::Oil: return BrushKind::Oil;
        case ShapeTexture::NaturalPencil: return BrushKind::NaturalPencil;
        case ShapeTexture::Watercolor: return BrushKind::Watercolor;
        default: return BrushKind::Crayon;
    }
}

Brush texture_brush(ShapeTexture texture, int thickness) {
    return Brush{thickness, kDefaultBrushSpacing, BrushShape::Round, texture_brush_kind(texture)};
}

// The clip the raster target applies, in the form a brush stamp understands, so
// a textured part is held back by the same selection the hard edges honour.
SelectionMask target_clip(raster::Target target) {
    const int width = target.pixels.width();
    const int height = target.pixels.height();
    if (target.clip == nullptr || !target.clip->active() || target.clip->empty())
        return SelectionMask(width, height);
    SelectionMask local(width, height);
    local.replace_region({0, 0, width, height}, target.clip->extract_region(target.bounds()));
    return local;
}

// Stamps a textured outline along the shape's path.
void stroke_texture(raster::Target target, std::span<const Point2f> points, int thickness,
                    ShapeTexture texture, Rgba8 color, bool closed) {
    if (points.size() < 2) return;
    const SelectionMask clip = target_clip(target);
    rasterize_brush_stroke(target.pixels, texture_brush(texture, thickness), color, clip, target.origin,
                           points, closed);
}

// The shape's interior, held back by the clip the raster target carries. It
// covers the same pixels a solid fill of the shape would.
SelectionMask interior_clip(raster::Target target, std::span<const Point2f> points) {
    const RectI bounds = target.pixels.bounds();
    SelectionMask interior(bounds.width, bounds.height);
    std::vector<Point2f> local_points;
    local_points.reserve(points.size());
    const float ox = static_cast<float>(target.origin.x);
    const float oy = static_cast<float>(target.origin.y);
    for (const Point2f& point : points) local_points.push_back({point.x - ox, point.y - oy});

    const RectI area = raster::bounds_points(local_points, 0).intersected(bounds);
    if (area.empty()) return interior;
    PixelBuffer coverage(area.width, area.height);
    raster::draw_polygon_fill(raster::Target{coverage, nullptr, {area.x, area.y}}, local_points, kWhite);
    std::vector<std::uint8_t> cells(static_cast<std::size_t>(area.width) * static_cast<std::size_t>(area.height));
    for (int y = 0; y < area.height; ++y) {
        const std::span<const Rgba8> row = std::as_const(coverage).row(y);
        for (int x = 0; x < area.width; ++x)
            cells[static_cast<std::size_t>(y) * static_cast<std::size_t>(area.width) + static_cast<std::size_t>(x)] =
                row[static_cast<std::size_t>(x)].a != 0 ? 1 : 0;
    }
    interior.assign_region(area, cells);
    if (target.clip != nullptr && target.clip->active() && !target.clip->empty())
        interior.intersect(target_clip(target));
    return interior;
}

// Stamps one stroke per diagonal line, which is the most expensive fill the
// tools have: the work grows with the square of a shape's height. Past this
// budget the hatch is widened, so a very large fill gets a slightly coarser
// texture instead of blocking the UI for seconds.
void hatch_texture(raster::Target target, std::span<const Point2f> points, int thickness,
                   ShapeTexture texture, Rgba8 color) {
    if (points.size() < kMinPolygonPoints) return;
    SelectionMask interior = interior_clip(target, points);
    if (interior.empty()) return;
    const RectI box = interior.bounds();
    const Brush brush = texture_brush(texture, thickness);
    const float gap = texture == ShapeTexture::Crayon
                          ? std::max(kCrayonHatchMinGap, static_cast<float>(thickness))
                          : std::max(1.0f, static_cast<float>(thickness) * kTouchingHatchGapRatio);
    float step = gap * std::numbers::sqrt2_v<float>;
    const float top = static_cast<float>(box.y);
    const float bottom = static_cast<float>(box.bottom());
    const float height = bottom - top;
    const float lines = (static_cast<float>(box.width) + height) / step;
    const float work = lines * height * std::numbers::sqrt2_v<float>;
    if (work > kHatchWorkBudget) step *= work / kHatchWorkBudget;
    const float ox = static_cast<float>(target.origin.x);
    const float oy = static_cast<float>(target.origin.y);
    for (float x = first_hatch_x(box, step); x < static_cast<float>(box.right()); x += step) {
        // Only the middle of the diagonal lands inside the box, so the strokes
        // at either end are cut to their visible part: a corner line does not
        // stamp its way across the empty region beside the shape.
        const float from = std::max(x, static_cast<float>(box.x));
        const float to = std::min(x + height, static_cast<float>(box.right()));
        if (to - from < kMinHatchStrokeLength) continue;
        const Point2f span[2]{
            {from + ox, top + (from - x) + oy},
            {to + ox, top + (to - x) + oy},
        };
        rasterize_brush_stroke(target.pixels, brush, color, interior, target.origin, span, false);
    }
}

}  // namespace

RectI shape::normalized_rect(Point2f a, Point2f b) {
    const int left = round_to_int(std::min(a.x, b.x));
    const int top = round_to_int(std::min(a.y, b.y));
    const int right = round_to_int(std::max(a.x, b.x));
    const int bottom = round_to_int(std::max(a.y, b.y));
    // The drag corners are the shape's outermost pixels, so a click still has a
    // pixel to draw and the box never collapses to nothing.
    return {left, top, std::max(1, right - left + 1), std::max(1, bottom - top + 1)};
}

bool shape::is_closed(ShapeId kind) {
    return kind != ShapeId::Line && kind != ShapeId::Curve;
}

Point2f shape::turned_about_middle(RectI box, Point2f point, float degrees) {
    if (degrees == 0.0f) return point;
    const Point2f middle = middle_of(box);
    const float radians = radians_from_degrees(degrees);
    const float cosine = std::cos(radians);
    const float sine = std::sin(radians);
    const float dx = point.x - middle.x;
    const float dy = point.y - middle.y;
    return {middle.x + dx * cosine - dy * sine, middle.y + dx * sine + dy * cosine};
}

std::vector<Point2f> shape::outline(ShapeId kind, Point2f a, Point2f b,
                                    std::span<const Point2f> polygon, float corner_radius) {
    if (kind == ShapeId::Polygon) return {polygon.begin(), polygon.end()};
    if (kind == ShapeId::Line) return {a, b};
    if (kind == ShapeId::Curve) {
        return curve_points(a, polygon.size() == 1 ? polygon.front() : default_bend(a, b), b);
    }

    const RectI box = normalized_rect(a, b);
    const auto [x0, y0, x1, y1] = edges_of(box);
    const Point2f center = midpoint({x0, y0}, {x1, y1});
    const float rx = (x1 - x0) / 2.0f;
    const float ry = (y1 - y0) / 2.0f;

    switch (kind) {
        case ShapeId::Rectangle: return {{x0, y0}, {x1, y0}, {x1, y1}, {x0, y1}};
        case ShapeId::RoundedRect: return rounded_box_points(box, corner_radius);
        case ShapeId::Oval: return ellipse_points(box);
        case ShapeId::Triangle: return {{center.x, y0}, {x1, y1}, {x0, y1}};
        case ShapeId::RightTriangle: return {{x0, y1}, {x0, y0}, {x1, y1}};
        case ShapeId::Diamond:
            return {{center.x, y0}, {x1, center.y}, {center.x, y1}, {x0, center.y}};
        case ShapeId::Pentagon: return regular_polygon(center, rx, ry, 5, -kQuarterTurnDegrees);
        case ShapeId::Hexagon: return regular_polygon(center, rx, ry, 6, 0.0f);
        case ShapeId::Star4: return star_points(center, rx, ry, 4, 0.38f);
        case ShapeId::Star5: return star_points(center, rx, ry, 5, 0.382f);
        case ShapeId::Star6: return star_points(center, rx, ry, 6, 0.577f);
        case ShapeId::ArrowRight:
        case ShapeId::ArrowLeft:
        case ShapeId::ArrowUp:
        case ShapeId::ArrowDown: return arrow_points(box, kind);
        case ShapeId::CalloutRounded: return callout_rounded_points(box);
        case ShapeId::CalloutOval: return callout_oval_points(box);
        case ShapeId::CalloutCloud: return callout_cloud_points(box);
        case ShapeId::Heart: return heart_points(box);
        case ShapeId::Lightning: return lightning_points(box);
        case ShapeId::Line:
        case ShapeId::Curve:
        case ShapeId::Polygon: break;
    }
    return {};
}

std::string shape::svg_commands(std::span<const Point2f> points, bool closed) {
    std::string commands;
    char buffer[64];
    for (std::size_t i = 0; i < points.size(); ++i) {
        std::snprintf(buffer, sizeof(buffer), "%s%.2f %.2f", i == 0 ? "M" : "L", points[i].x,
                      points[i].y);
        if (!commands.empty()) commands.push_back(' ');
        commands += buffer;
    }
    if (closed && !points.empty()) commands += " Z";
    return commands;
}

std::string shape::gallery_commands(ShapeId kind, RectI box) {
    if (kind == ShapeId::Polygon) return svg_commands(polygon_glyph(box), true);
    const Point2f top_left{static_cast<float>(box.x), static_cast<float>(box.y)};
    const BoxEdges edges = edges_of(box);
    return svg_commands(outline(kind, top_left, {edges.right, edges.bottom}, {}), is_closed(kind));
}

namespace {

// Paints the shape's interior into `fill_target` and its border into
// `outline_target`, which are the same target when both go to one picture.
// Returns the outline of a shape whose fill and border are flat colors laid
// along a path, which can leave gaps between the two; empty otherwise.
std::vector<Point2f> paint_shape(raster::Target fill_target, raster::Target outline_target, ShapeId kind,
                                 Point2f a, Point2f b, std::span<const Point2f> polygon,
                                 const ShapeOptions& options, Rgba8 outline_color, Rgba8 fill_color,
                                 float rotation_degrees) {
    // An open shape has no interior, so a fill texture cannot be laid down.
    const bool open = !shape::is_closed(kind);
    const bool wants_outline = options.outline != ShapeTexture::None;
    const bool wants_fill = !open && options.fill != ShapeTexture::None;
    const bool solid_outline = options.outline == ShapeTexture::Solid;
    const bool solid_fill = options.fill == ShapeTexture::Solid;
    const int thickness = line_thickness(options);
    const RectI box = shape::normalized_rect(a, b);
    const bool plain = rotation_degrees == 0.0f && (solid_outline || !wants_outline) &&
                       (solid_fill || !wants_fill);

    // Rectangle, ellipse and rounded rectangle keep their own primitives: they
    // are exact at every size, where a sampled outline would cut thin corners.
    // A texture is stamped along the sampled path instead.
    if (plain) {
        switch (kind) {
        case ShapeId::Rectangle:
            if (wants_fill) raster::draw_rect_fill(fill_target, box, fill_color);
            if (wants_outline) raster::draw_rect_outline(outline_target, box, thickness, outline_color);
            return {};
        case ShapeId::Oval:
            if (wants_fill) raster::draw_ellipse_fill(fill_target, box, fill_color);
            if (wants_outline)
                raster::draw_ellipse_outline(outline_target, box, thickness, outline_color);
            return {};
        case ShapeId::RoundedRect:
            if (wants_fill)
                raster::draw_rounded_rect_fill(fill_target, box, options.corner_radius, fill_color);
            if (wants_outline)
                raster::draw_rounded_rect_outline(outline_target, box, options.corner_radius, thickness,
                                                  outline_color);
            return {};
        default: break;
        }
    }

    std::vector<Point2f> points = turned_outline(kind, a, b, polygon, rotation_degrees,
                                                 static_cast<float>(options.corner_radius));
    if (points.size() < 2) return {};
    if (wants_fill) {
        if (solid_fill) {
            raster::draw_polygon_fill(fill_target, points, fill_color);
        } else {
            hatch_texture(fill_target, points, thickness, options.fill, fill_color);
        }
    }
    if (wants_outline) {
        if (solid_outline) {
            raster::draw_polyline(outline_target, points, thickness, outline_color, !open);
        } else {
            stroke_texture(outline_target, points, thickness, options.outline, outline_color, !open);
        }
    }
    // The repair only has the two flat colors to go by, so it is for the solid
    // pair; a texture covers its own boundary with its own grain.
    if (wants_fill && wants_outline && solid_fill && solid_outline) return points;
    return {};
}

}  // namespace

void rasterize_shape(raster::Target target, ShapeId kind, Point2f a, Point2f b,
                     std::span<const Point2f> polygon, const ShapeOptions& options,
                     Rgba8 outline_color, Rgba8 fill_color, float rotation_degrees) {
    const std::vector<Point2f> repair = paint_shape(target, target, kind, a, b, polygon, options, outline_color,
                                                    fill_color, rotation_degrees);
    if (!repair.empty()) bridge_fill_to_outline(target, repair, line_thickness(options), fill_color, outline_color);
}

namespace {

std::optional<ShapeArt> shape_art(ShapeId kind, Point2f a, Point2f b, std::span<const Point2f> polygon,
                                  const ShapePaint& paint, float rotation, RectI canvas) {
    const ShapeOptions& options = paint.options;
    const bool open = !shape::is_closed(kind);
    const bool wants_outline = options.outline != ShapeTexture::None;
    const bool wants_fill = !open && options.fill != ShapeTexture::None;
    const bool solid_outline = options.outline == ShapeTexture::Solid;
    const bool solid_fill = options.fill == ShapeTexture::Solid;
    const int thickness = line_thickness(options);
    const bool plain = rotation == 0.0f && (solid_outline || !wants_outline) && (solid_fill || !wants_fill);

    ShapeArt art;
    art.opacity = options.opacity;

    if (plain) {
        PixelBuffer none;
        raster::RectSink fill_rects;
        raster::RectSink outline_rects;
        const raster::Target fill{none, nullptr, {0, 0}, &fill_rects, canvas};
        const raster::Target outline{none, nullptr, {0, 0}, &outline_rects, canvas};
        const std::vector<Point2f> repair =
            paint_shape(fill, outline, kind, a, b, polygon, options, paint.outline, paint.fill, rotation);
        if (wants_fill && solid_fill) art.layers.push_back({paint.fill, fill_rects.take()});
        if (wants_outline && solid_outline) art.layers.push_back({paint.outline, outline_rects.take()});
        if (!repair.empty()) art.repair = repair_area(repair, thickness, canvas);
        return art;
    }

    std::vector<Point2f> points =
        turned_outline(kind, a, b, polygon, rotation, static_cast<float>(options.corner_radius));
    if (points.size() < 2) return art;

    if (wants_fill) {
        PixelBuffer none;
        raster::RectSink fill_rects;
        raster::draw_polygon_fill(raster::Target{none, nullptr, {0, 0}, &fill_rects, canvas}, points,
                                  solid_fill ? paint.fill : kWhite);
        std::vector<RectI> rects = fill_rects.take();
        if (!rects.empty()) {
            if (solid_fill) {
                art.layers.push_back({paint.fill, std::move(rects)});
            } else {
                art.patterns.push_back({texture_brush_kind(options.fill), paint.fill, thickness, std::move(rects)});
            }
        }
    }

    if (wants_outline) {
        if (solid_outline) {
            PixelBuffer none;
            raster::RectSink outline_rects;
            raster::draw_polyline(raster::Target{none, nullptr, {0, 0}, &outline_rects, canvas}, points, thickness,
                                  paint.outline, !open);
            std::vector<RectI> rects = outline_rects.take();
            if (!rects.empty()) art.layers.push_back({paint.outline, std::move(rects)});
        } else {
            art.strokes.push_back({texture_brush_kind(options.outline), paint.outline, thickness, std::move(points), !open});
            return art;
        }
    }

    if (wants_fill && wants_outline && solid_fill && solid_outline && art.layers.size() == 2)
        art.repair = repair_area(points, thickness, canvas);
    return art;
}

std::optional<ShapeArt> open_polygon_art(std::span<const Point2f> points, const ShapePaint& paint, RectI canvas) {
    ShapeArt art;
    art.opacity = paint.options.opacity;
    if (paint.options.outline == ShapeTexture::None) return art;
    const int thickness = line_thickness(paint.options);
    if (paint.options.outline == ShapeTexture::Solid) {
        PixelBuffer none;
        raster::RectSink rects;
        raster::draw_polyline(raster::Target{none, nullptr, {0, 0}, &rects, canvas}, points, thickness, paint.outline,
                              false);
        art.layers.push_back({paint.outline, rects.take()});
        return art;
    }
    art.strokes.push_back({texture_brush_kind(paint.options.outline), paint.outline, thickness,
                           std::vector<Point2f>(points.begin(), points.end()), false});
    return art;
}

}  // namespace

namespace {

bool commit_on_card(ToolContext& context, ShapeId kind, Point2f a, Point2f b, std::span<const Point2f> polygon,
                    const ShapePaint& paint, float rotation) {
    if (!context.document.engine_info().paints_art) return false;
    const std::optional<ShapeArt> art = shape_art(kind, a, b, polygon, paint, rotation, context.document.bounds());
    if (!art) return false;
    StrokeRecorder recorder(context.document);
    const std::optional<RectI> painted = context.document.paint().paint_art(*art, &context.document.selection());
    if (!painted) return false;
    if (!painted->empty()) recorder.commit(context.history);
    return true;
}

}  // namespace

namespace {

// The look a shape drawn by `button` gets from the options and colors as they
// stand now.
ShapePaint paint_for(const ToolContext& context, PointerButton button) {
    return {context.shape_options, context.colors.ink(button), context.colors.other_ink(button)};
}

bool same_look(const ShapePaint& a, const ShapePaint& b) {
    return a.options.kind == b.options.kind && a.options.outline == b.options.outline &&
           a.options.fill == b.options.fill && a.options.thickness == b.options.thickness &&
           a.options.corner_radius == b.options.corner_radius && a.options.opacity == b.options.opacity &&
           a.outline == b.outline && a.fill == b.fill;
}

// The pixel a point lands on.
Point2f pixel_of(Point2f point) {
    return {static_cast<float>(round_to_int(point.x)), static_cast<float>(round_to_int(point.y))};
}

// The slope halfway between two neighbouring 45 degree steps.
constexpr float kHalfStepSlope = 0.41421356f;

// The end of a line from `start` towards `end`, turned to the nearest 45 degree step.
Point2f snapped_line_end(Point2f start, Point2f end) {
    const Point2f from = pixel_of(start);
    const Point2f to = pixel_of(end);
    const float dx = to.x - from.x;
    const float dy = to.y - from.y;
    const float across = std::abs(dx);
    const float down = std::abs(dy);
    if (down <= across * kHalfStepSlope) return {to.x, from.y};
    if (across <= down * kHalfStepSlope) return {from.x, to.y};
    const float side = std::round((across + down) / 2.0f);
    return {from.x + std::copysign(side, dx), from.y + std::copysign(side, dy)};
}

// Paints the preview with the same code the commit runs: on a transparent sheet
// laid over the document, held back by the same selection. The sheet only
// costs memory where it is painted, and only the squares it is painted in are
// shown. A shape in flat colors is drawn by the graphics card instead when it
// holds the canvas and the window can show what it draws.
template <typename Paint, typename MakeArt>
void publish_preview(ShapePreview& preview, bool card_pictures, ToolContext& context, RectI area, int thickness,
                     Paint paint, MakeArt make_art) {
    const Scoped timed(context.document.telemetry(), Step::ShapePreview);
    DisplayPort& display = context.document.display();
    if (preview.on_card) display.hide_art();
    preview.on_card = false;
    preview.pixels = PixelBuffer();
    preview.region = {};
    preview.tiles.clear();
    ++preview.revision;
    if (area.empty()) return;

    // Textured edges reach a little past the geometry.
    const int pad = 2 * thickness + 2;
    preview.region = area.grown(pad).intersected(context.document.bounds());
    if (preview.region.empty()) return;

    if (card_pictures && context.document.engine_info().paints_art) {
        const std::optional<ShapeArt> art = make_art(context.document.bounds());
        if (art && display.show_art(*art, preview.region, &context.document.selection())) {
            preview.on_card = true;
            return;
        }
    }

    PixelBuffer sheet(preview.region.width, preview.region.height, kTransparent);
    const PixelBuffer blank = sheet;
    paint(raster::Target{sheet, &context.document.selection(), {preview.region.x, preview.region.y}});
    for (const RectI& square : painted_squares(sheet, blank, kShapePreviewTileSize))
        preview.tiles.push_back(square.moved({preview.region.x, preview.region.y}));
    preview.pixels = std::move(sheet);
}

void publish_shape(ShapePreview& preview, bool card_pictures, ToolContext& context, ShapeId kind, Point2f a,
                   Point2f b, std::span<const Point2f> polygon, const ShapePaint& paint,
                   float rotation = 0.0f) {
    const int thickness = line_thickness(paint.options);
    publish_preview(
        preview, card_pictures, context, shape_bounds(kind, a, b, polygon, thickness, rotation), thickness,
        [&](raster::Target target) {
            rasterize_shape(target, kind, a, b, polygon, paint.options, paint.outline, paint.fill, rotation);
        },
        [&](RectI canvas) { return shape_art(kind, a, b, polygon, paint, rotation, canvas); });
}

// A polygon still being laid out is only its edges so far.
void publish_open_polygon(ShapePreview& preview, bool card_pictures, ToolContext& context,
                          std::span<const Point2f> points, const ShapePaint& paint) {
    const ShapeOptions& options = paint.options;
    const int thickness = line_thickness(options);
    publish_preview(
        preview, card_pictures, context, raster::bounds_points(points, thickness), thickness,
        [&](raster::Target target) {
            if (options.outline == ShapeTexture::None || points.size() < 2) return;
            if (options.outline == ShapeTexture::Solid) {
                raster::draw_polyline(target, points, thickness, paint.outline, false);
            } else {
                stroke_texture(target, points, thickness, options.outline, paint.outline, false);
            }
        },
        [&](RectI canvas) {
            return points.size() < 2 ? std::nullopt : open_polygon_art(points, paint, canvas);
        });
}

// A handle orientation matching the line slope, for the grip at one of its ends.
SelectionHandle line_handle(Point2f a, Point2f b) {
    const float dx = std::abs(b.x - a.x);
    const float dy = std::abs(b.y - a.y);
    if (dx >= 2.0f * dy) return SelectionHandle::E;
    if (dy >= 2.0f * dx) return SelectionHandle::N;
    return (b.x - a.x) * (b.y - a.y) >= 0.0f ? SelectionHandle::Nw : SelectionHandle::Ne;
}

// Where a resized drag box may reach: the pointer is not held to the canvas, as
// it is not while a shape is first dragged out.
constexpr RectI kUnboundedBox{-(1 << 20), -(1 << 20), 1 << 21, 1 << 21};

}  // namespace

void ShapeTool::on_pointer_down(ToolContext& context, Point2f position, PointerButton button) {
    const bool repicked = context.shape_options.kind != m_kind;
    if (m_pending && !repicked && grab_pending(context, position)) return;
    m_press_painted = m_pending || (repicked && holds_shape());
    if (m_press_painted) finalize(context);
    if (m_curve_pending) {
        m_bending = true;
        m_curve_control = position;
        invalidate_preview(context);
        return;
    }
    if (context.shape_options.kind != ShapeId::Polygon) {
        start_drag(context, position, button);
        return;
    }
    if (!m_polygon_open) {
        m_kind = ShapeId::Polygon;
        m_polygon_open = true;
        m_polygon = {position};
        m_polygon_presses = {position};
        m_paint = paint_for(context, button);
        m_button = button;
        update_preview(context, position);
        return;
    }
    // Either the pointer or the end of the edge on show can reach the first vertex.
    const Point2f vertex = next_vertex(context, position);
    if (m_polygon.size() >= kMinPolygonPoints &&
        std::min(distance(position, m_polygon.front()), distance(vertex, m_polygon.front())) <=
            kClosePolygonDistance) {
        close_polygon(context);
        return;
    }
    // Two clicks in the same spot are the double-click that closes the polygon.
    if (std::min(distance(position, m_polygon_presses.back()), distance(vertex, m_polygon.back())) <=
        kRepeatedVertexDistance)
        return;
    m_polygon.push_back(vertex);
    m_polygon_presses.push_back(position);
    update_preview(context, position);
}

void ShapeTool::on_pointer_move(ToolContext& context, Point2f position) {
    if (m_edit != Edit::None) {
        edit_pending(context, position);
        return;
    }
    if (m_bending) {
        m_curve_control = position;
        invalidate_preview(context);
        return;
    }
    if (m_pending) {
        hover_pending(context, position);
        return;
    }
    if (!m_dragging && !m_polygon_open) return;
    update_preview(context, position);
}

void ShapeTool::on_pointer_up(ToolContext& context, Point2f position) {
    if (m_edit != Edit::None) {
        edit_pending(context, position);
        m_edit = Edit::None;
        remember_pending();
        m_interaction.move_dragging = false;
        m_interaction.rotate_active = false;
        hover_pending(context, position);
        return;
    }
    if (m_bending) {
        m_curve_control = position;
        commit_curve(context);
        return;
    }
    if (m_polygon_open) {
        // The polygon only closes on an explicit click, Enter or double-click.
        update_preview(context, position);
        return;
    }
    if (!m_dragging) return;
    m_dragging = false;
    // A click that only painted the last shape leaves no dot of its own.
    if (m_press_painted && distance(m_origin, position) * context.zoom <= kClickSlop) {
        hide_preview(context);
        return;
    }
    if (m_kind == ShapeId::Curve && distance(m_origin, position) >= 1.0f) {
        // The first drag only lays out the baseline; the next one bends it.
        m_curve_pending = true;
        m_curve_end = constrained_end(context, position);
        m_curve_control = midpoint(m_origin, m_curve_end);
        invalidate_preview(context);
        return;
    }
    finish_drag(context, position);
}

void ShapeTool::on_key_pressed(ToolContext& context, std::string_view text) {
    if (m_pending) {
        if (text == kKeyEnter) commit_pending(context);
        if (text == kKeyEscape) cancel_pending(context);
        return;
    }
    if (m_curve_pending) {
        if (text == kKeyEnter) commit_curve(context);
        if (text == kKeyEscape) cancel_curve(context);
        return;
    }
    if (!m_polygon_open) return;
    if (text == kKeyEnter) {
        close_polygon(context);
        return;
    }
    if (text == kKeyEscape) cancel_polygon(context);
}

void ShapeTool::on_double_click(ToolContext& context) {
    if (m_curve_pending) {
        commit_curve(context);
        return;
    }
    if (!m_polygon_open) return;
    // Slint reports the double click after the second press already placed a
    // vertex, so drop that near-duplicate before closing.
    if (m_polygon.size() >= 2 &&
        distance(m_polygon_presses.back(), m_polygon_presses[m_polygon_presses.size() - 2]) <=
            kDoubleClickVertexDistance)
        m_polygon.pop_back();
    close_polygon(context);
}

void ShapeTool::on_deactivate(ToolContext& context) {
    finalize(context);
    m_dragging = false;
    hide_preview(context);
}

Point2f ShapeTool::constrained_end(const ToolContext& context, Point2f end) const {
    if (!context.shift) return end;
    if (!shape::is_closed(m_kind)) return snapped_line_end(m_origin, end);
    const int x = round_to_int(m_origin.x);
    const int y = round_to_int(m_origin.y);
    const int dx = round_to_int(end.x) - x;
    const int dy = round_to_int(end.y) - y;
    const float side = static_cast<float>(std::max(std::abs(dx), std::abs(dy)));
    return {x + std::copysign(side, end.x - m_origin.x),
            y + std::copysign(side, end.y - m_origin.y)};
}

Point2f ShapeTool::next_vertex(const ToolContext& context, Point2f position) const {
    return context.shift ? snapped_line_end(m_polygon.back(), position) : position;
}

void ShapeTool::start_drag(ToolContext& context, Point2f position, PointerButton button) {
    m_dragging = true;
    m_kind = context.shape_options.kind;
    m_paint = paint_for(context, button);
    m_button = button;
    m_rotation = 0.0f;
    m_origin = position;
    update_preview(context, position);
}

void ShapeTool::update_preview(ToolContext& context, Point2f cursor) {
    m_cursor = m_polygon_open ? next_vertex(context, cursor) : cursor;
    if (!m_polygon_open) m_drag_end = constrained_end(context, cursor);
    invalidate_preview(context);
}

void ShapeTool::finish_drag(ToolContext& context, Point2f end) {
    m_cursor = end;
    m_end = constrained_end(context, end);
    m_pending = true;
    m_pending_steps.clear();
    remember_pending();
    invalidate_preview(context);
}

void ShapeTool::commit_curve(ToolContext& context) {
    const Point2f control = m_curve_control;
    m_curve_pending = false;
    m_bending = false;
    hide_preview(context);
    commit_shape(context, ShapeId::Curve, m_origin, m_curve_end, {&control, 1}, m_paint);
}

void ShapeTool::cancel_curve(ToolContext& context) {
    if (!m_curve_pending) return;
    m_curve_pending = false;
    m_bending = false;
    hide_preview(context);
}

void ShapeTool::close_polygon(ToolContext& context) {
    if (!m_polygon_open) return;
    const std::vector<Point2f> vertices = m_polygon;
    m_polygon_open = false;
    m_polygon.clear();
    m_polygon_presses.clear();
    hide_preview(context);
    if (vertices.size() >= kMinPolygonPoints) {
        commit_shape(context, ShapeId::Polygon, m_origin, m_cursor, vertices, m_paint);
    } else if (vertices.size() == 2) {
        // Too few points to close, but the edge between them was laid down.
        commit_shape(context, ShapeId::Line, vertices.front(), vertices.back(), {}, m_paint);
    }
}

void ShapeTool::cancel_polygon(ToolContext& context) {
    if (!m_polygon_open) return;
    m_polygon_open = false;
    m_polygon.clear();
    m_polygon_presses.clear();
    hide_preview(context);
}

void ShapeTool::finalize(ToolContext& context) {
    commit_pending(context);
    if (m_curve_pending) commit_curve(context);
    close_polygon(context);
}

void ShapeTool::commit_pending(ToolContext& context) {
    if (!m_pending) return;
    m_pending = false;
    m_pending_steps.clear();
    m_edit = Edit::None;
    hide_preview(context);
    commit_shape(context, m_kind, m_origin, m_end, {}, m_paint, m_rotation);
}

void ShapeTool::cancel_pending(ToolContext& context) {
    if (!m_pending) return;
    m_pending = false;
    m_pending_steps.clear();
    m_edit = Edit::None;
    hide_preview(context);
}

void ShapeTool::remember_pending() {
    const PendingState state{m_origin, m_end, m_rotation};
    if (!m_pending_steps.empty()) {
        const PendingState& last = m_pending_steps.back();
        if (last.origin.x == state.origin.x && last.origin.y == state.origin.y && last.end.x == state.end.x &&
            last.end.y == state.end.y && last.rotation == state.rotation)
            return;
    }
    m_pending_steps.push_back(state);
}

bool ShapeTool::undo_pending(ToolContext& context) {
    if (!m_pending) return false;
    if (m_pending_steps.size() <= 1) {
        cancel_pending(context);
        return true;
    }
    m_pending_steps.pop_back();
    const PendingState& state = m_pending_steps.back();
    m_origin = state.origin;
    m_end = state.end;
    m_rotation = state.rotation;
    m_edit = Edit::None;
    m_interaction = {};
    invalidate_preview(context);
    return true;
}

ShapeTool::Grab ShapeTool::grab_at(const ToolContext& context, Point2f position) const {
    if (m_kind == ShapeId::Line) {
        const std::array ends{m_origin, m_end};
        for (int i = 0; i < static_cast<int>(ends.size()); ++i) {
            // A grip sits in the middle of the pixel the end lands on.
            const Point2f centre = pixel_of(ends[static_cast<std::size_t>(i)]);
            if (distance({centre.x + 0.5f, centre.y + 0.5f}, position) * context.zoom <= kHandleHitRadius)
                return {Edit::Endpoint, std::nullopt, i};
        }
        if (distance_to_segment(position, m_origin, m_end) * context.zoom <= kHandleHitRadius)
            return {Edit::Move, std::nullopt, 0};
        return {};
    }
    // The box is hit-tested as if it were upright: the pointer is turned back
    // by the angle the shape has been turned.
    const RectI box = shape::normalized_rect(m_origin, m_end);
    const Point2f local = shape::turned_about_middle(box, position, -m_rotation);
    if (const std::optional<SelectionHandle> handle = handle_at(box, local, context.zoom))
        return {Edit::Box, handle, 0};
    if (box.contains(local)) return {Edit::Move, std::nullopt, 0};
    if (in_rotate_zone(box, local, context.zoom)) return {Edit::Rotate, std::nullopt, 0};
    return {};
}

bool ShapeTool::grab_pending(ToolContext& context, Point2f position) {
    const Grab grab = grab_at(context, position);
    if (grab.edit == Edit::None) return false;
    m_edit = grab.edit;
    m_press = position;
    m_origin_before = m_origin;
    m_end_before = m_end;
    m_rotation_before = m_rotation;
    m_box_before = shape::normalized_rect(m_origin, m_end);
    m_endpoint = grab.endpoint;
    m_interaction = {};
    switch (grab.edit) {
        case Edit::Box:
            m_handle = *grab.handle;
            m_interaction.resize_handle = m_handle;
            break;
        case Edit::Endpoint: m_interaction.resize_handle = line_handle(m_origin, m_end); break;
        case Edit::Move:
            m_interaction.move_hover = true;
            m_interaction.move_dragging = true;
            break;
        case Edit::Rotate:
            m_bearing_before = bearing_degrees(middle_of(m_box_before), position);
            m_interaction.rotate_hover = true;
            m_interaction.rotate_active = true;
            m_interaction.rotate_centre = middle_of(m_box_before);
            break;
        case Edit::None: break;
    }
    return true;
}

void ShapeTool::edit_pending(ToolContext& context, Point2f position) {
    switch (m_edit) {
        case Edit::Endpoint: {
            const Point2f anchor = m_endpoint == 0 ? m_end : m_origin;
            (m_endpoint == 0 ? m_origin : m_end) = context.shift ? snapped_line_end(anchor, position) : position;
            break;
        }
        case Edit::Move: {
            const Point2f offset{std::round(position.x - m_press.x), std::round(position.y - m_press.y)};
            m_origin = {m_origin_before.x + offset.x, m_origin_before.y + offset.y};
            m_end = {m_end_before.x + offset.x, m_end_before.y + offset.y};
            break;
        }
        case Edit::Rotate: {
            const float turn = wrap_degrees(bearing_degrees(middle_of(m_box_before), position) - m_bearing_before);
            float degrees = m_rotation_before + turn;
            // Snap the angle the shape ends up at, not the turn made in this drag.
            if (context.shift) degrees = std::round(degrees / kRotateStepDegrees) * kRotateStepDegrees;
            m_rotation = wrap_degrees(degrees);
            break;
        }
        case Edit::Box: {
            // Every frame starts from the box the drag began with, so the shape
            // never inherits what an earlier frame rounded away. The pointer is
            // turned back into the upright box, and the box that comes out
            // swings around the middle it had, so the corner opposite the grip
            // stays where it was on the paper.
            const Point2f local = shape::turned_about_middle(m_box_before, position, -m_rotation);
            const RectI box = resized_bounds(m_box_before, m_handle, local, kUnboundedBox, context.shift);
            const Point2f middle =
                shape::turned_about_middle(m_box_before, middle_of(box), m_rotation);
            const Point2f origin{std::round(middle.x - static_cast<float>(box.width - 1) / 2.0f),
                                 std::round(middle.y - static_cast<float>(box.height - 1) / 2.0f)};
            m_origin = origin;
            m_end = {origin.x + static_cast<float>(box.width - 1),
                     origin.y + static_cast<float>(box.height - 1)};
            break;
        }
        case Edit::None: break;
    }
    invalidate_preview(context);
    if (m_edit == Edit::Rotate) m_interaction.rotate_centre = middle_of(shape::normalized_rect(m_origin, m_end));
}

void ShapeTool::clear_hover() {
    if (m_edit == Edit::None) {
        m_interaction = {};
        return;
    }
    m_interaction.move_hover = false;
    m_interaction.rotate_hover = false;
}

void ShapeTool::hover_pending(ToolContext& context, Point2f position) {
    const Grab grab = grab_at(context, position);
    m_interaction = {};
    m_interaction.move_hover = grab.edit == Edit::Move;
    m_interaction.rotate_hover = grab.edit == Edit::Rotate;
    m_interaction.rotate_centre = middle_of(shape::normalized_rect(m_origin, m_end));
    if (grab.edit == Edit::Box) m_interaction.resize_handle = *grab.handle;
    if (grab.edit == Edit::Endpoint) m_interaction.resize_handle = line_handle(m_origin, m_end);
}

void ShapeTool::hide_preview(ToolContext& context) {
    m_preview_stale = false;
    m_preview.visible = false;
    m_preview.frame.reset();
    m_preview.points.clear();
    m_preview.pixels = PixelBuffer();
    m_preview.region = {};
    m_preview.tiles.clear();
    if (m_preview.on_card) context.document.display().hide_art();
    m_preview.on_card = false;
    m_preview.opacity = 1.0f;
    m_interaction = {};
}

bool ShapeTool::holds_shape() const noexcept {
    return m_pending || m_curve_pending || m_polygon_open || m_dragging;
}

void ShapeTool::invalidate_preview(ToolContext&) {
    ShapePreview& preview = m_preview;
    preview.visible = true;
    preview.frame.reset();
    preview.points.clear();
    preview.rotation = 0.0f;
    if (m_pending) {
        if (shape::is_closed(m_kind)) {
            preview.frame = shape::normalized_rect(m_origin, m_end);
            preview.rotation = m_rotation;
        } else {
            preview.points = {pixel_of(m_origin), pixel_of(m_end)};
        }
    } else if (m_curve_pending) {
        preview.points = {pixel_of(m_origin), pixel_of(m_curve_end), pixel_of(m_curve_control)};
    } else if (m_dragging && !shape::is_closed(m_kind)) {
        preview.points = {pixel_of(m_origin), pixel_of(m_drag_end)};
    }
    m_preview_stale = true;
}

bool ShapeTool::preview_line_thin(const ToolContext& context) const {
    return context.zoom > 0.0f && static_cast<float>(m_paint.options.thickness) * context.zoom < 1.0f;
}

ShapePaint ShapeTool::preview_paint(const ToolContext& context) const {
    ShapePaint paint = m_paint;
    if (preview_line_thin(context))
        paint.options.thickness = std::max(paint.options.thickness, ceil_to_int(1.0f / context.zoom));
    return paint;
}

void ShapeTool::paint_preview(ToolContext& context) {
    const ShapePaint paint = preview_paint(context);
    m_preview_thickness = paint.options.thickness;
    // A line drawn wider than chosen is fainter, to show it is really thinner.
    // A filled shape keeps its own opacity, since its fill is not thinned.
    const bool filled = !m_curve_pending && !m_polygon_open && shape::is_closed(m_kind) &&
                        m_paint.options.fill != ShapeTexture::None;
    m_preview.opacity = m_paint.options.opacity * (preview_line_thin(context) && !filled ? 0.5f : 1.0f);
    if (m_pending) {
        publish_shape(m_preview, m_card_pictures, context, m_kind, m_origin, m_end, {}, paint, m_rotation);
    } else if (m_curve_pending) {
        publish_shape(m_preview, m_card_pictures, context, ShapeId::Curve, m_origin, m_curve_end,
                      {&m_curve_control, 1}, paint);
    } else if (m_polygon_open) {
        std::vector<Point2f> points = m_polygon;
        points.push_back(m_cursor);
        publish_open_polygon(m_preview, m_card_pictures, context, points, paint);
    } else if (m_dragging) {
        const Point2f middle = midpoint(m_origin, m_drag_end);
        const std::span<const Point2f> bend =
            m_kind == ShapeId::Curve ? std::span<const Point2f>(&middle, 1) : std::span<const Point2f>();
        publish_shape(m_preview, m_card_pictures, context, m_kind, m_origin, m_drag_end, bend, paint);
    }
}

void ShapeTool::on_frame(ToolContext& context) {
    // The shape follows the options as they stand, whatever told the tool of a change.
    if (holds_shape()) {
        const ShapePaint now = paint_for(context, m_button);
        if (!same_look(now, m_paint)) {
            m_paint = now;
            invalidate_preview(context);
        }
    }
    // Zooming out can make the line too thin to see, and zooming in can let it
    // go back to its own thickness.
    if (holds_shape() && !m_preview_stale && preview_paint(context).options.thickness != m_preview_thickness)
        invalidate_preview(context);
    if (!m_preview_stale) return;
    m_preview_stale = false;
    paint_preview(context);
}

void ShapeTool::on_options_changed(ToolContext& context) {
    if (!holds_shape()) return;
    // Picking another shape finishes this one.
    if (context.shape_options.kind != m_kind && !m_dragging) {
        finalize(context);
        return;
    }
    m_paint = paint_for(context, m_button);
    invalidate_preview(context);
}

bool ShapeTool::on_cancel(ToolContext& context) {
    // A drag paints nothing until the release - it only publishes a preview -
    // so abandoning it is dropping that preview.
    if (!m_dragging && !m_polygon_open && !m_curve_pending && !m_pending) return false;
    cancel_pending(context);
    cancel_polygon(context);
    cancel_curve(context);
    m_dragging = false;
    hide_preview(context);
    return true;
}

}  // namespace lsp
