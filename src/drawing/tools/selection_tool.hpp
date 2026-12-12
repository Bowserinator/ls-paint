#pragma once

#include <optional>
#include <string_view>
#include <vector>

#include "drawing/selection/selection_ops.hpp"
#include "drawing/tools/selection_handles.hpp"
#include "drawing/tools/tool.hpp"

namespace lsp {

class SelectionTool final : public ITool {
public:
    [[nodiscard]] ToolDescriptor descriptor() const noexcept override {
        return {ToolId::Selection, "selection", false, false, false};
    }
    [[nodiscard]] ToolInteraction interaction() const noexcept override { return m_interaction; }
    void clear_hover() override;
    [[nodiscard]] const std::vector<Point2f>& preview_points() const noexcept { return m_preview_points; }

    void on_pointer_down(ToolContext& context, Point2f position, PointerButton button) override;
    void on_pointer_move(ToolContext& context, Point2f position) override;
    void on_pointer_up(ToolContext& context, Point2f position) override;
    void on_key_pressed(ToolContext& context, std::string_view text) override;
    bool on_cancel(ToolContext& context) override;
    void on_deactivate(ToolContext& context) override;

private:
    enum class Drag { None, Marquee, Contents, Resize, Rotate };

    void finish_contents_drag(ToolContext& context);
    void finish_resize_drag(ToolContext& context, Point2f position);
    // Scaling always applies to the contents, not just the outline.
    void lift_for_resize(ToolContext& context);
    // Lifts the selection's contents if they are not floating yet, reading only
    // the pixels they cover.
    void lift_selection(ToolContext& context);
    // Puts the document back to the selection the drag began with, with the
    // contents lifted, which they are read for once per drag.
    void restore_lifted(ToolContext& context);
    void rotate_to(ToolContext& context, Point2f position, bool exact = false);
    void finish_rotate_drag(ToolContext& context, Point2f position);

    // Keeps the selection as it is now, for the undo step the drag ends with.
    void remember_selection(ToolContext& context);
    // Records the drag as one undo step from the snapshot to the current state.
    void push_drag_edit(ToolContext& context);

    Drag m_drag = Drag::None;
    Point2f m_marquee_anchor;
    Point2f m_contents_start;
    // Offset the contents drag has applied so far.
    int m_contents_dx = 0;
    int m_contents_dy = 0;
    // Lasso vertices, or the traced path in freehand mode.
    std::vector<Point2f> m_polygon;

    // The selection as it was when a contents/resize drag started, so undo
    // hands back exactly what the drag began with — including the floating
    // copy, which by then may have been translated, rotated or rescaled.
    SelectionMask m_mask_before;
    std::optional<FloatingContents> m_float_before;
    // The selection's contents lifted as the drag began, when nothing floated
    // then, so a frame that starts over does not read the canvas again.
    std::optional<FloatingContents> m_lifted;
    // Whether the contents are being shown stretched, without resampling.
    bool m_stretching = false;

    SelectionHandle m_handle = SelectionHandle::Nw;
    RectI m_resize_bounds;   // bounds the drag started from
    RectI m_resize_applied;  // bounds currently applied

    // A rotate drag pivots on the contents' centre when the press landed, and
    // measures the turn from the angle pressed, so the contents follow the
    // pointer instead of jumping to it.
    Point2f m_rotate_centre;
    float m_rotate_angle_start = 0.0f;
    // Clockwise turn the last frame applied, in [-180, 180).
    float m_rotate_degrees = 0.0f;
    bool m_turn_previewed = false;
    std::vector<Point2f> m_preview_points;
    ToolInteraction m_interaction;
};

}  // namespace lsp
