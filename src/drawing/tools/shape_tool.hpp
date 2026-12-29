#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "core/raster.hpp"
#include "util/types.hpp"
#include "drawing/tools/selection_handles.hpp"
#include "drawing/tools/tool.hpp"
#include "drawing/tools/tool_options.hpp"

// Shape tool: the whole shape vocabulary of mspaint, its outline geometry, and
// the rasterizer that turns a finished drag into pixels.
//
// `shape::outline()` is the single source of geometry: the ribbon glyphs and
// the committed raster read the same point list, and the drag preview is
// painted by the committed raster itself, so what the user sees while dragging
// is what lands on the canvas.
namespace lsp {

struct ToolContext;

// What the shape tool shows while a gesture is running.
struct ShapePreview {
    bool visible = false;
    // The shape as the commit will paint it, on a transparent sheet, and where
    // the sheet's top left sits in the document.
    PixelBuffer pixels;
    RectI region;
    // The squares of the sheet, in the document, that the shape was painted in.
    // Nothing needs showing anywhere else.
    std::vector<RectI> tiles;
    // Whether the picture is held by the graphics card instead, over `region`.
    bool on_card = false;
    float opacity = 1.0f;
    // Differs whenever the pixels do.
    std::uint64_t revision = 0;
    // What the shape can be grabbed by while it is still editable: the box that
    // carries its resize grips, and the pixels of the points (the ends of a
    // line, the ends and bend of a curve) that are grabbed one by one.
    std::optional<RectI> frame;
    std::vector<Point2f> points;
    // How far the frame, and the shape in it, is turned about its middle, in
    // degrees clockwise.
    float rotation = 0.0f;
};

namespace shape {

// The drag rectangle of the two corners, at least 1x1 so a click still has an
// outline to draw.
[[nodiscard]] RectI normalized_rect(Point2f a, Point2f b);

// Open shapes (line, curve) can only ever be stroked, never filled.
[[nodiscard]] bool is_closed(ShapeId kind);

// Outline of `kind` in canvas pixels. ShapeId::Polygon returns `polygon`
// unchanged and ShapeId::Curve bends towards its single point, if it has one;
// every other kind ignores it. `corner_radius` is the corner of a rounded
// rectangle.
[[nodiscard]] std::vector<Point2f> outline(ShapeId kind, Point2f a, Point2f b,
                                           std::span<const Point2f> polygon,
                                           float corner_radius = kGlyphCornerRadius);

// `point` turned clockwise by `degrees` about the middle of `box`'s pixels.
[[nodiscard]] Point2f turned_about_middle(RectI box, Point2f point, float degrees);

[[nodiscard]] std::string svg_commands(std::span<const Point2f> points, bool closed);

// Glyph for the shape gallery, drawn inside `box`.
[[nodiscard]] std::string gallery_commands(ShapeId kind, RectI box);

}  // namespace shape

// Paints `kind` into `target`. `outline_color` draws the border and
// `fill_color` the interior, matching mspaint's Color 1 / Color 2 split. A
// closed shape can be turned by `rotation_degrees` about the middle of its box.
void rasterize_shape(raster::Target target, ShapeId kind, Point2f a, Point2f b,
                     std::span<const Point2f> polygon, const ShapeOptions& options,
                     Rgba8 outline_color, Rgba8 fill_color, float rotation_degrees = 0.0f);

// The options and the two colors a shape is painted with.
struct ShapePaint {
    ShapeOptions options;
    Rgba8 outline;
    Rgba8 fill;
};

class ShapeTool final : public ITool {
public:
    [[nodiscard]] ToolDescriptor descriptor() const noexcept override {
        return {ToolId::Shape, "shape", false, true, false};
    }
    [[nodiscard]] ToolInteraction interaction() const noexcept override { return m_interaction; }
    void clear_hover() override;
    [[nodiscard]] const ShapePreview& preview() const noexcept { return m_preview; }
    // Whether a shape is being laid out or waits to be painted.
    [[nodiscard]] bool holds_shape() const noexcept;
    void set_card_pictures(bool on) noexcept { m_card_pictures = on; }

    void on_pointer_down(ToolContext& context, Point2f position, PointerButton button) override;
    void on_pointer_move(ToolContext& context, Point2f position) override;
    void on_pointer_up(ToolContext& context, Point2f position) override;
    void on_key_pressed(ToolContext& context, std::string_view text) override;
    void on_double_click(ToolContext& context) override;
    bool on_cancel(ToolContext& context) override;
    void on_deactivate(ToolContext& context) override;
    void on_frame(ToolContext& context) override;
    void on_options_changed(ToolContext& context) override;

    // Steps the pending shape back by one edit, or drops it once it is back to
    // how it was first drawn. False when no shape is pending.
    bool undo_pending(ToolContext& context);

private:
    // What a drag on a pending shape is moving.
    enum class Edit { None, Box, Endpoint, Move, Rotate };

    [[nodiscard]] Point2f constrained_end(const ToolContext& context, Point2f end) const;
    // Where the next vertex of the open polygon goes for a pointer at `position`.
    [[nodiscard]] Point2f next_vertex(const ToolContext& context, Point2f position) const;
    void start_drag(ToolContext& context, Point2f position, PointerButton button);
    void update_preview(ToolContext& context, Point2f cursor);
    void finish_drag(ToolContext& context, Point2f end);
    void commit_curve(ToolContext& context);
    void cancel_curve(ToolContext& context);
    void close_polygon(ToolContext& context);
    void cancel_polygon(ToolContext& context);
    // Paints whatever shape is still being worked on.
    void finalize(ToolContext& context);

    // A finished drag stays unpainted so it can still be resized. A press
    // elsewhere, Enter, picking another shape or leaving the tool paints it;
    // Escape drops it. A press that paints it also begins the next shape.
    void commit_pending(ToolContext& context);
    void cancel_pending(ToolContext& context);
    [[nodiscard]] bool grab_pending(ToolContext& context, Point2f position);
    void edit_pending(ToolContext& context, Point2f position);
    void hover_pending(ToolContext& context, Point2f position);
    // What a press at `position` on the pending shape would take hold of.
    struct Grab {
        Edit edit = Edit::None;
        std::optional<SelectionHandle> handle;
        int endpoint = 0;
    };
    [[nodiscard]] Grab grab_at(const ToolContext& context, Point2f position) const;
    void hide_preview(ToolContext& context);

    // Records what the shape looks like now. The grips follow at once, the
    // pixels are painted when the next frame is shown.
    void invalidate_preview(ToolContext& context);
    void paint_preview(ToolContext& context);
    // The shape's paint with the line thick enough to show on screen at the
    // current zoom.
    [[nodiscard]] ShapePaint preview_paint(const ToolContext& context) const;
    // Whether the line has to be drawn thicker than chosen to show on screen.
    [[nodiscard]] bool preview_line_thin(const ToolContext& context) const;

    bool m_dragging = false;
    // Whether the press in progress also painted the shape before it.
    bool m_press_painted = false;
    PointerButton m_button = PointerButton::Primary;
    bool m_preview_stale = false;
    int m_preview_thickness = 0;
    ShapeId m_kind = ShapeId::Rectangle;
    ShapePaint m_paint;
    Point2f m_origin{};
    Point2f m_end{};
    Point2f m_cursor{};
    Point2f m_drag_end{};
    std::vector<Point2f> m_polygon;
    // The press behind each vertex, which Shift can leave away from the vertex.
    std::vector<Point2f> m_polygon_presses;
    bool m_polygon_open = false;
    bool m_curve_pending = false;
    bool m_bending = false;
    Point2f m_curve_end{};
    Point2f m_curve_control{};

    // The pending shape's geometry after each finished edit, oldest first.
    struct PendingState {
        Point2f origin;
        Point2f end;
        float rotation = 0.0f;
    };
    void remember_pending();
    std::vector<PendingState> m_pending_steps;

    bool m_pending = false;
    Edit m_edit = Edit::None;
    SelectionHandle m_handle = SelectionHandle::Nw;
    RectI m_box_before;
    int m_endpoint = 0;
    float m_rotation = 0.0f;
    // The shape as it was when the drag on it began.
    Point2f m_press{};
    Point2f m_origin_before{};
    Point2f m_end_before{};
    float m_rotation_before = 0.0f;
    float m_bearing_before = 0.0f;
    bool m_card_pictures = false;
    ShapePreview m_preview;
    ToolInteraction m_interaction;
};

}  // namespace lsp
