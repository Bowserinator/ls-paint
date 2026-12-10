#include "drawing/tools/fill_tool.hpp"

#include "drawing/tools/stroke_recorder.hpp"
#include "drawing/tools/tool_context.hpp"
#include "util/math.hpp"

namespace lsp {

void FillTool::on_pointer_down(ToolContext& context, Point2f position, PointerButton button) {
    StrokeRecorder recorder(context.document);
    const Point2i seed{floor_to_int(position.x), floor_to_int(position.y)};
    const RectI dirty = context.document.paint().fill(seed, context.colors.ink(button), &context.document.selection());
    if (dirty.empty()) return;
    recorder.commit(context.history);
}

}  // namespace lsp
