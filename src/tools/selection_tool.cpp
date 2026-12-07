#include "tools/selection_tool.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <string_view>

#include "history/commands/selection_edit_command.hpp"
#include "tools/tool_context.hpp"
#include "utils/key_text.hpp"
#include "utils/math.hpp"

namespace lsp {

namespace {

// A click this close to the polygon's first vertex closes the lasso.
constexpr float kClosePolygonDistance = 6.0f;

// How far from a corner a press still starts a turn, and the turn below which
// a drag is treated as a click.
constexpr float kRotateHitRadius = 24.0f;
constexpr float kMinRotateDegrees = 1.0f;

RectI rect_from_corners(Point2f a, Point2f b) {
    const int left = floor_to_int(std::min(a.x, b.x));
    const int top = floor_to_int(std::min(a.y, b.y));
    const int right = ceil_to_int(std::max(a.x, b.x));
    const int bottom = ceil_to_int(std::max(a.y, b.y));
    return {left, top, right - left, bottom - top};
}

// The marquee between two corners. A press that never left its pixel selects
// nothing, so a plain click deselects.
RectI marquee_rect(Point2f a, Point2f b) {
    if (floor_to_int(a.x) == floor_to_int(b.x) && floor_to_int(a.y) == floor_to_int(b.y)) return {};
    return rect_from_corners(a, b);
}

// Records whether a press at the pointer would grab a grip, so the UI can show
// the pointer for it.
void update_resize_hover(ToolContext& context, Point2f position) {
    const SelectionMask& selection = context.document.selection();
    const RectI bounds = selection.bounds();
    context.ui.resize.cursor = ResizeCursor::None;
    if (!selection.active() || bounds.empty()) return;
    // The turn pointer owns the space around a corner.
    if (context.ui.rotate.hover) return;
    if (const std::optional<SelectionHandle> handle = handle_at(bounds, position, context.zoom))
        context.ui.resize.cursor = resize_cursor_for(*handle);
}

// Records whether a press at the pointer would start a turn, so the UI can
// show it.
void update_rotate_hover(ToolContext& context, Point2f position) {
    const SelectionMask& selection = context.document.selection();
    const RectI bounds = selection.bounds();
    context.ui.rotate.hover =
        selection.active() && !bounds.empty() && in_rotate_zone(bounds, position, context.zoom);
}

// Records whether a press at the pointer would take hold of the selection to
// move it: anywhere inside it that no grip claims.
void update_move_hover(ToolContext& context, Point2f position) {
    const SelectionMask& selection = context.document.selection();
    const RectI bounds = selection.bounds();
    context.ui.move.hover = selection.active() && !bounds.empty() && bounds.contains(position) &&
                            !handle_at(bounds, position, context.zoom);
}

Point2f rect_centre(RectI bounds) {
    return {static_cast<float>(bounds.x) + bounds.width / 2.0f,
            static_cast<float>(bounds.y) + bounds.height / 2.0f};
}

// The point a turn pivots on: the centre of the run of turns the contents are
// already in, otherwise the centre of the selection.
Point2f rotate_pivot(RectI bounds, const std::optional<FloatingContents>& floating) {
    if (floating && floating->rotation != 0.0f) return rect_centre(floating->turn_bounds);
    return rect_centre(bounds);
}

}  // namespace

bool in_rotate_zone(RectI bounds, Point2f position, float zoom) {
    if (handle_at(bounds, position, zoom) || bounds.contains(position)) return false;
    constexpr std::array kCorners{SelectionHandle::Nw, SelectionHandle::Ne, SelectionHandle::Se,
                                  SelectionHandle::Sw};
    for (const SelectionHandle corner : kCorners)
        if (distance(handle_anchor(bounds, corner), position) <= kRotateHitRadius) return true;
    return false;
}

float bearing_degrees(Point2f centre, Point2f position) {
    return degrees_from_radians(std::atan2(position.y - centre.y, position.x - centre.x));
}

namespace {

// The sides of a box a grip moves.
struct MovedSides {
    bool west;
    bool east;
    bool north;
    bool south;
};

MovedSides sides_moved_by(SelectionHandle handle) {
    return {handle == SelectionHandle::Nw || handle == SelectionHandle::Sw || handle == SelectionHandle::W,
            handle == SelectionHandle::Ne || handle == SelectionHandle::Se || handle == SelectionHandle::E,
            handle == SelectionHandle::Nw || handle == SelectionHandle::Ne || handle == SelectionHandle::N,
            handle == SelectionHandle::Sw || handle == SelectionHandle::Se || handle == SelectionHandle::S};
}

// How far a box may stretch along one axis: from the fixed side to the canvas
// edge the grip heads for, or around its middle when the grip leaves the axis
// alone.
int room_along(int start, int length, bool toward_low, bool toward_high, int low, int high) {
    if (toward_high) return high - start;
    if (toward_low) return start + length - low;
    return std::min(2 * start + length - 2 * low, 2 * high - (2 * start + length));
}

// Where a box of `length` starts along one axis, given which side stays put.
// A box that grows around its middle keeps its middle.
int origin_along(int start, int start_length, int length, bool toward_low, bool toward_high, int low,
                 int high) {
    int origin = start;
    if (toward_low)
        origin = start + start_length - length;
    else if (!toward_high)
        origin = start + static_cast<int>(std::floor((start_length - length) / 2.0));
    return std::clamp(origin, low, std::max(low, high - length));
}

// The box dragging `handle` to `position` makes when it keeps the proportions
// of `start`. One scale factor, worked out from `start` alone, sizes both sides,
// so no frame of the drag depends on the one before it. A corner follows the
// pointer on whichever axis it has travelled further along, an edge grip scales
// the other axis around its middle.
RectI resized_keeping_aspect(RectI start, SelectionHandle handle, Point2f position, RectI canvas) {
    const auto [west, east, north, south] = sides_moved_by(handle);
    const int px = round_to_int(position.x);
    const int py = round_to_int(position.y);

    const int wanted_width = east ? px + 1 - start.x : west ? start.right() - px : start.width;
    const int wanted_height = south ? py + 1 - start.y : north ? start.bottom() - py : start.height;
    const float across = static_cast<float>(wanted_width) / static_cast<float>(start.width);
    const float down = static_cast<float>(wanted_height) / static_cast<float>(start.height);

    float scale = across;
    if ((west || east) && (north || south))
        scale = std::max(across, down);
    else if (north || south)
        scale = down;

    const int room_x = room_along(start.x, start.width, west, east, canvas.x, canvas.right());
    const int room_y = room_along(start.y, start.height, north, south, canvas.y, canvas.bottom());
    // Never smaller than the smallest box that still has the proportions.
    const float smallest =
        std::max(1.0f / static_cast<float>(start.width), 1.0f / static_cast<float>(start.height));
    scale = std::min({std::max(scale, smallest), static_cast<float>(room_x) / static_cast<float>(start.width),
                      static_cast<float>(room_y) / static_cast<float>(start.height)});

    const int width = std::clamp(round_to_int(static_cast<float>(start.width) * scale), 1,
                                 std::max(1, room_x));
    const int height = std::clamp(round_to_int(static_cast<float>(start.height) * scale), 1,
                                  std::max(1, room_y));
    return {origin_along(start.x, start.width, width, west, east, canvas.x, canvas.right()),
            origin_along(start.y, start.height, height, north, south, canvas.y, canvas.bottom()), width,
            height};
}

}  // namespace

std::optional<SelectionHandle> handle_at(RectI bounds, Point2f position, float zoom) {
    if (bounds.width < kMinHandleSpan || bounds.height < kMinHandleSpan) return std::nullopt;
    for (const SelectionHandle handle : kSelectionHandles)
        if (distance(handle_anchor(bounds, handle), position) * zoom <= kHandleHitRadius) return handle;
    return std::nullopt;
}

ResizeCursor resize_cursor_for(SelectionHandle handle) {
    switch (handle) {
        case SelectionHandle::N:
        case SelectionHandle::S: return ResizeCursor::Vertical;
        case SelectionHandle::E:
        case SelectionHandle::W: return ResizeCursor::Horizontal;
        case SelectionHandle::Nw:
        case SelectionHandle::Se: return ResizeCursor::DiagonalNwSe;
        case SelectionHandle::Ne:
        case SelectionHandle::Sw: break;
    }
    return ResizeCursor::DiagonalNeSw;
}

RectI resized_bounds(RectI start, SelectionHandle handle, Point2f position, RectI canvas,
                     bool keep_aspect) {
    if (keep_aspect && start.width > 0 && start.height > 0)
        return resized_keeping_aspect(start, handle, position, canvas);

    int left = start.x;
    int top = start.y;
    int right = start.x + start.width;
    int bottom = start.y + start.height;

    const int px = round_to_int(position.x);
    const int py = round_to_int(position.y);

    const bool west = handle == SelectionHandle::Nw || handle == SelectionHandle::Sw ||
                      handle == SelectionHandle::W;
    const bool east = handle == SelectionHandle::Ne || handle == SelectionHandle::Se ||
                      handle == SelectionHandle::E;
    const bool north = handle == SelectionHandle::Nw || handle == SelectionHandle::Ne ||
                       handle == SelectionHandle::N;
    const bool south = handle == SelectionHandle::Sw || handle == SelectionHandle::Se ||
                       handle == SelectionHandle::S;

    if (west) left = std::clamp(px, canvas.x, canvas.right() - 1);
    if (east) right = std::clamp(px + 1, canvas.x + 1, canvas.right());
    if (north) top = std::clamp(py, canvas.y, canvas.bottom() - 1);
    if (south) bottom = std::clamp(py + 1, canvas.y + 1, canvas.bottom());

    // Dragging an edge past its opposite parks it one pixel away instead of
    // collapsing or flipping the selection.
    if (west && left >= right) left = right - 1;
    if (east && right <= left) right = left + 1;
    if (north && top >= bottom) top = bottom - 1;
    if (south && bottom <= top) bottom = top + 1;

    return {left, top, right - left, bottom - top};
}

Point2f handle_anchor(RectI bounds, SelectionHandle handle) {
    const float left = static_cast<float>(bounds.x);
    const float top = static_cast<float>(bounds.y);
    const float right = static_cast<float>(bounds.x + bounds.width - 1);
    const float bottom = static_cast<float>(bounds.y + bounds.height - 1);
    const float mid_x = left + (right - left) / 2.0f;
    const float mid_y = top + (bottom - top) / 2.0f;
    switch (handle) {
        case SelectionHandle::Nw: return {left, top};
        case SelectionHandle::N: return {mid_x, top};
        case SelectionHandle::Ne: return {right, top};
        case SelectionHandle::E: return {right, mid_y};
        case SelectionHandle::Se: return {right, bottom};
        case SelectionHandle::S: return {mid_x, bottom};
        case SelectionHandle::Sw: return {left, bottom};
        case SelectionHandle::W: return {left, mid_y};
    }
    return {left, top};
}

void SelectionTool::on_pointer_down(ToolContext& context, Point2f position, PointerButton button) {
    // The badge belongs to a free pointer over the rotate zone: any press takes
    // it away, and a press that starts a turn raises it again.
    context.ui.rotate.hover = false;
    context.ui.rotate.rotating = false;
    context.ui.resize = {};
    context.ui.move = {};
    if (button == PointerButton::Secondary) return;  // reserved for the context menu

    const SelectionShape shape = context.shape;
    SelectionMask& selection = context.document.selection();

    if (shape == SelectionShape::Polygon && !m_polygon.empty()) {
        if (m_polygon.size() >= kMinPolygonPoints && distance(position, m_polygon.front()) <= kClosePolygonDistance) {
            context.commit_selection();
            selection.fill_polygon(m_polygon);
            m_polygon.clear();
        } else {
            m_polygon.push_back(position);
        }
        context.ui.selection.points = m_polygon;
        return;
    }

    const RectI bounds = selection.bounds();
    if (selection.active() && !bounds.empty()) {
        // The grips sit on the border, which is also inside the selection, so
        // they win over "drag the contents around".
        if (const std::optional<SelectionHandle> handle = handle_at(bounds, position, context.zoom)) {
            m_drag = Drag::Resize;
            m_handle = *handle;
            context.ui.resize.cursor = resize_cursor_for(*handle);
            m_resize_bounds = bounds;
            m_resize_applied = bounds;
            remember_selection(context);
            return;
        }

        // Dragging inside an active selection moves its contents; anywhere else
        // starts a new marquee/lasso that replaces it.
        if (bounds.contains(position)) {
            m_contents_start = position;
            m_contents_dx = 0;
            m_contents_dy = 0;
            remember_selection(context);
            m_drag = Drag::Contents;
            context.ui.move.dragging = true;
            return;
        }

        // Just outside a corner the press starts a turn instead of a new
        // marquee.
        if (in_rotate_zone(bounds, position, context.zoom)) {
            remember_selection(context);
            m_rotate_centre = rotate_pivot(bounds, m_float_before);
            m_rotate_angle_start = bearing_degrees(m_rotate_centre, position);
            m_rotate_degrees = 0.0f;
            context.ui.rotate.hover = true;
            context.ui.rotate.rotating = true;
            m_drag = Drag::Rotate;
            return;
        }
    }

    // A new selection replaces the old one, which applies a floating one first.
    context.commit_selection();

    if (shape == SelectionShape::Polygon) {
        m_polygon.push_back(position);
        context.ui.selection.points = m_polygon;
        return;
    }

    m_marquee_anchor = position;
    m_drag = Drag::Marquee;
    m_polygon.clear();
    if (shape == SelectionShape::Freehand) m_polygon = {position};
    context.ui.selection.points = m_polygon;
}

void SelectionTool::on_pointer_move(ToolContext& context, Point2f position) {
    SelectionMask& selection = context.document.selection();

    // A drag in flight owns the badge, and so does a lasso being laid out; a
    // free pointer over the rotate zone raises it.
    const bool idle = m_drag == Drag::None && m_polygon.empty();
    if (idle)
        update_rotate_hover(context, position);
    else
        context.ui.rotate.hover = false;

    if (idle)
        update_resize_hover(context, position);
    else if (m_drag != Drag::Resize)
        context.ui.resize = {};

    if (idle && context.ui.resize.cursor == ResizeCursor::None)
        update_move_hover(context, position);
    else if (m_drag != Drag::Contents)
        context.ui.move = {};

    if (m_drag == Drag::Contents) {
        const int dx = round_to_int(position.x - m_contents_start.x);
        const int dy = round_to_int(position.y - m_contents_start.y);
        if (dx == m_contents_dx && dy == m_contents_dy) return;

        // The lift only happens once the contents actually move: a press that
        // never travels leaves the layer — and the history — alone.
        std::optional<FloatingContents>& floating = context.document.floating();
        const RectI before = contents_footprint(floating);
        lift_selection(context);
        if (floating) translate_contents(selection, *floating, dx - m_contents_dx, dy - m_contents_dy);

        m_contents_dx = dx;
        m_contents_dy = dy;
        // Only where the contents were and are has changed.
        context.document.mark_dirty(before.united(contents_footprint(floating)));
        return;
    }

    if (m_drag == Drag::Resize) {
        const RectI next = resized_bounds(m_resize_bounds, m_handle, position, context.document.bounds(),
                                          context.shift);
        if (next == m_resize_applied) return;
        m_resize_applied = next;
        std::optional<FloatingContents>& floating = context.document.floating();
        const RectI before = contents_footprint(floating);
        if (context.document.backend().uses_graphics_card()) {
            // The card draws the contents stretched to the box, so no frame
            // resamples anything: the drag's end does that once.
            if (!m_stretching) restore_lifted(context);
            if (floating) {
                m_stretching = true;
                stretch_contents(selection, *floating, next);
                context.document.mark_dirty(before.united(contents_footprint(floating)).united(next));
                return;
            }
        }
        // Rebuild from the drag's snapshot, and let the resize resample the
        // lifted originals: no frame ever scales up what the last one thinned.
        restore_lifted(context);
        (void)resize_selection(selection, floating, next);
        context.document.mark_dirty(before.united(contents_footprint(floating)));
        return;
    }

    if (m_drag == Drag::Rotate) {
        rotate_to(context, position);
        return;
    }

    // The rubber band runs from the last click to the pointer, so the outline
    // shows the edge the next click would place.
    if (m_drag == Drag::None && context.shape == SelectionShape::Polygon && !m_polygon.empty()) {
        context.ui.selection.points = m_polygon;
        context.ui.selection.points.push_back(position);
        return;
    }

    if (m_drag != Drag::Marquee) return;
    if (context.shape == SelectionShape::Rectangular)
        context.document.selection().fill_rect(marquee_rect(m_marquee_anchor, position));
    else
        m_polygon.push_back(position);
    context.ui.selection.points = m_polygon;
}

void SelectionTool::on_pointer_up(ToolContext& context, Point2f position) {
    if (m_drag == Drag::Contents) {
        finish_contents_drag(context);
        return;
    }
    if (m_drag == Drag::Resize) {
        finish_resize_drag(context, position);
        return;
    }
    if (m_drag == Drag::Rotate) {
        finish_rotate_drag(context, position);
        return;
    }
    if (m_drag != Drag::Marquee) return;

    if (context.shape == SelectionShape::Rectangular)
        context.document.selection().fill_rect(marquee_rect(m_marquee_anchor, position));
    else
        context.document.selection().fill_polygon(m_polygon);

    m_polygon.clear();
    m_drag = Drag::None;
    context.ui.selection.points.clear();
}

void SelectionTool::on_key_pressed(ToolContext& context, std::string_view text) {
    // Escape abandons a marquee that is still being drawn, and the view's copy
    // of the path goes with it.
    if (text != kKeyEscape) return;
    if (m_polygon.empty() && m_drag == Drag::None) return;
    m_polygon.clear();
    m_drag = Drag::None;
    context.ui.selection.points.clear();
}

void SelectionTool::remember_selection(ToolContext& context) {
    m_mask_before = context.document.selection();
    m_float_before = context.document.floating();
    m_lifted.reset();
    m_stretching = false;
}

void SelectionTool::finish_contents_drag(ToolContext& context) {
    std::optional<FloatingContents>& floating = context.document.floating();

    // A drag that ends where it began never happened: put the contents back
    // rather than leaving a lift that shows nothing new.
    if (m_contents_dx == 0 && m_contents_dy == 0 && !m_float_before && floating) floating.reset();

    context.document.mark_dirty(context.document.bounds());
    push_drag_edit(context);
    m_drag = Drag::None;
    // The pointer is still over what it moved.
    context.ui.move = {true, false};
}

void SelectionTool::finish_resize_drag(ToolContext& context, Point2f position) {
    SelectionMask& selection = context.document.selection();
    std::optional<FloatingContents>& floating = context.document.floating();

    const RectI next = resized_bounds(m_resize_bounds, m_handle, position, context.document.bounds(),
                                          context.shift);
    // Always rebuild from the snapshot: the last frame may be somewhere else
    // entirely, and a drag that came back to the start has to end up pristine.
    selection = m_mask_before;
    floating = m_float_before;
    if (next != m_resize_bounds) {
        lift_for_resize(context);
        (void)resize_selection(selection, floating, next);
    }

    push_drag_edit(context);

    context.document.mark_dirty(context.document.bounds());
    m_stretching = false;
    m_lifted.reset();
    m_drag = Drag::None;
    update_resize_hover(context, position);
}

void SelectionTool::rotate_to(ToolContext& context, Point2f position) {
    float degrees = wrap_degrees(bearing_degrees(m_rotate_centre, position) - m_rotate_angle_start);
    if (context.shift) {
        // Snap the angle the contents end up at, not the turn made in this drag.
        const float held = m_float_before ? m_float_before->rotation : 0.0f;
        degrees = wrap_degrees(std::round((held + degrees) / kRotateStepDegrees) * kRotateStepDegrees - held);
    }
    if (degrees == m_rotate_degrees) return;
    m_rotate_degrees = degrees;

    // Rebuild from the drag's snapshot, the way the resize drag does, so every
    // frame turns the pixels the drag began with instead of the last frame's
    // sampling. A drag that has not turned yet leaves the snapshot alone, which
    // keeps a press in the zone from lifting the contents.
    SelectionMask& selection = context.document.selection();
    std::optional<FloatingContents>& floating = context.document.floating();
    const RectI before = contents_footprint(floating);
    selection = m_mask_before;
    floating = m_float_before;
    if (std::abs(degrees) >= kMinRotateDegrees) {
        restore_lifted(context);
        (void)rotate_contents(PixelBuffer{}, selection, floating, degrees, context.vacated_fill());
    }
    context.document.mark_dirty(before.united(contents_footprint(floating)));
}

void SelectionTool::lift_selection(ToolContext& context) {
    SelectionMask& selection = context.document.selection();
    std::optional<FloatingContents>& floating = context.document.floating();
    if (!needs_lift(selection, floating)) return;
    const RectI area = selection.bounds();
    lift_contents(context.document.read_block(area), selection, floating, context.vacated_fill(),
                  {area.x, area.y});
}

void SelectionTool::restore_lifted(ToolContext& context) {
    context.document.selection() = m_mask_before;
    std::optional<FloatingContents>& floating = context.document.floating();
    floating = m_float_before;
    if (floating) return;
    if (m_lifted) {
        floating = m_lifted;
        return;
    }
    lift_selection(context);
    m_lifted = floating;
}

void SelectionTool::lift_for_resize(ToolContext& context) { restore_lifted(context); }

void SelectionTool::finish_rotate_drag(ToolContext& context, Point2f position) {
    rotate_to(context, position);
    context.ui.rotate.rotating = false;
    update_rotate_hover(context, position);
    m_drag = Drag::None;
    if (std::abs(m_rotate_degrees) < kMinRotateDegrees) return;

    // The turn is one edit, like the menu's rotate: undo hands back the
    // selection and the contents exactly as the drag found them.
    push_drag_edit(context);
}

bool SelectionTool::on_cancel(ToolContext& context) {
    // A gesture in progress is abandoned by putting the mask and the hovering
    // block back where the press found them: the same work for a marquee, a
    // contents move, a resize and a rotation, since all of them rebuild from
    // those snapshots.
    const bool dragging = m_drag != Drag::None;
    const bool lassoing = !m_polygon.empty();
    if (!dragging && !lassoing) return false;
    context.document.selection() = std::move(m_mask_before);
    context.document.floating() = std::move(m_float_before);
    m_lifted.reset();
    m_stretching = false;
    context.document.mark_dirty(context.document.bounds());
    context.ui.rotate = {};
    context.ui.resize = {};
    context.ui.move = {};
    context.ui.selection.points.clear();
    m_polygon.clear();
    m_drag = Drag::None;
    return true;
}

void SelectionTool::on_deactivate(ToolContext& context) {
    // A tool switch abandons a gesture in flight, like Escape, but leaves a
    // hovering block alone: switching tools must not throw away a paste.
    if (m_drag != Drag::None || !m_polygon.empty()) {
        on_cancel(context);
        return;
    }
    context.ui.rotate = {};
    context.ui.resize = {};
    context.ui.move = {};
}

void SelectionTool::push_drag_edit(ToolContext& context) {
    SelectionEdit edit;
    edit.mask_before = std::move(m_mask_before);
    edit.float_before = std::move(m_float_before);
    edit.mask_after = context.document.selection();
    edit.float_after = context.document.floating();
    if (edit.empty()) return;
    context.history.push(make_selection_edit(std::move(edit)));
}

}  // namespace lsp
