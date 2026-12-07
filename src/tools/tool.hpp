#pragma once

#include <string_view>

#include "core/types.hpp"

namespace lsp {

struct ToolContext;

enum class ToolId {
    None, Selection, Resize, Rotate,
    Pencil, Brush, Fill, Shape, Text, Eraser, Dropper, Magnify
};

enum class PointerButton { Primary, Secondary };

enum class SelectionShape { Rectangular, Freehand, Polygon };

class ITool {
public:
    virtual ~ITool() = default;

    // Whether a gesture of the tool may be applied away from the UI thread:
    // it only edits the document and the history, and only reads the brush and
    // the colors from the context.
    [[nodiscard]] virtual bool runs_off_ui_thread() const noexcept { return false; }

    virtual void on_pointer_down(ToolContext& context, Point2f position, PointerButton button) = 0;
    virtual void on_pointer_move(ToolContext&, Point2f) {}
    virtual void on_pointer_up(ToolContext&, Point2f) {}
    // Enter/Escape while no gesture is in flight.
    virtual void on_key_pressed(ToolContext&, std::string_view /*text*/) {}
    virtual void on_double_click(ToolContext&) {}
    // Escape while a gesture is in flight. Returns true when the tool abandoned
    // the gesture, so no further pointer events belong to it.
    virtual bool on_cancel(ToolContext&) { return false; }
    // The tool was deselected: release anything transient it was holding.
    virtual void on_deactivate(ToolContext&) {}
    // The window is about to show a frame. A tool that puts off painting its
    // preview until it is going to be seen does it here.
    virtual void on_frame(ToolContext&) {}
    // The colors or the tool's options changed while the tool holds work that
    // has not been painted yet.
    virtual void on_options_changed(ToolContext&) {}
};

}  // namespace lsp
