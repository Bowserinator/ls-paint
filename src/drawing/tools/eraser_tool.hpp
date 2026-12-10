#pragma once

#include "drawing/tools/brush_stroke_tool.hpp"
#include "drawing/tools/tool_context.hpp"

namespace lsp {

class EraserTool final : public BrushStrokeTool {
public:
    [[nodiscard]] ToolDescriptor descriptor() const noexcept override {
        return {ToolId::Eraser, "eraser", true, true, true};
    }

protected:
    Rgba8 stroke_color(ToolContext& context, PointerButton) const override {
        return context.colors.ink(PointerButton::Secondary);
    }
    // A picture that is see-through is erased down to nothing, not painted
    // over with the background color.
    bool erases(ToolContext& context) const override { return context.document.transparent_background(); }
};

}  // namespace lsp
