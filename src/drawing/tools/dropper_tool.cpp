#include "drawing/tools/dropper_tool.hpp"

#include "drawing/tools/tool_context.hpp"
#include "util/math.hpp"

namespace lsp {

void DropperTool::on_pointer_down(ToolContext& context, Point2f position, PointerButton button) {
    const int x = floor_to_int(position.x);
    const int y = floor_to_int(position.y);
    if (!context.document.bounds().contains(x, y)) return;
    // Only the pixel under the pointer is read, not the picture.
    const PixelBuffer pixel = context.document.display_region({x, y, 1, 1});
    if (!pixel.contains(0, 0)) return;
    Rgba8 picked = pixel.at(0, 0);
    picked.a = kChannelMax;
    context.colors.for_button(button) = picked;
}

}  // namespace lsp
