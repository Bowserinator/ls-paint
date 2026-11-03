#include "tools/fill_tool.hpp"

#include "tools/stroke_recorder.hpp"
#include "tools/tool_context.hpp"
#include "utils/math.hpp"

namespace lsp {

void FillTool::on_pointer_down(ToolContext& context, Point2f position, PointerButton button) {
    StrokeRecorder recorder(context.document);
    const Point2i seed{floor_to_int(position.x), floor_to_int(position.y)};
    const RectI dirty = context.document.backend().fill(seed, context.colors.ink(button), &context.document.selection());
    if (dirty.empty()) return;
    recorder.touch(dirty);
    recorder.commit(context.history);
}

}  // namespace lsp
