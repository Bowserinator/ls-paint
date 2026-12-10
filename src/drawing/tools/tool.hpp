#pragma once

#include <optional>
#include <string_view>

#include "drawing/tools/selection_handles.hpp"
#include "util/types.hpp"

namespace lsp {

struct ToolContext;

enum class ToolId {
    None,
    Selection,
    Resize,
    Rotate,
    Pencil,
    Brush,
    Fill,
    Shape,
    Text,
    Eraser,
    Dropper,
    Magnify
};

enum class PointerButton { Primary, Secondary };
enum class SelectionShape { Rectangular, Freehand, Polygon };

// Metadata describing a tool's threading, selection, and option behavior.
struct ToolDescriptor {
    ToolId id = ToolId::None;
    std::string_view name;
    bool runs_off_ui_thread = false;
    bool commits_selection_on_down = true;
    bool uses_brush_options = false;
};

// Pure-geometry interaction cues exposed by the active tool.
struct ToolInteraction {
    std::optional<SelectionHandle> resize_handle;
    bool move_hover = false;
    bool move_dragging = false;
    bool rotate_hover = false;
    bool rotate_active = false;
    Point2f rotate_centre{};
};

// Base interface for canvas tools.
class ITool {
public:
    virtual ~ITool() = default;

    [[nodiscard]] virtual ToolDescriptor descriptor() const noexcept = 0;

    [[nodiscard]] bool runs_off_ui_thread() const noexcept { return descriptor().runs_off_ui_thread; }

    [[nodiscard]] virtual ToolInteraction interaction() const noexcept { return {}; }
    virtual void clear_hover() {}

    virtual void on_pointer_down(ToolContext& context, Point2f position, PointerButton button) = 0;
    virtual void on_pointer_move(ToolContext&, Point2f) {}
    virtual void on_pointer_up(ToolContext&, Point2f) {}

    virtual void on_key_pressed(ToolContext&, std::string_view /*text*/) {}
    virtual void on_double_click(ToolContext&) {}

    virtual bool on_cancel(ToolContext&) { return false; }
    virtual void on_deactivate(ToolContext&) {}
    virtual void on_frame(ToolContext&) {}
    virtual void on_options_changed(ToolContext&) {}
};

}  // namespace lsp
