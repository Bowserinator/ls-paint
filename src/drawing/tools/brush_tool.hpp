#pragma once

#include "drawing/tools/brush_stroke_tool.hpp"
#include "drawing/tools/tool_context.hpp"

namespace lsp {

// Paints with the brush type picked in the Brushes dropdown.
class BrushTool final : public BrushStrokeTool {
public:
    [[nodiscard]] ToolDescriptor descriptor() const noexcept override {
        return {ToolId::Brush, "brush", true, true, true};
    }

protected:
    Rgba8 stroke_color(ToolContext& context, PointerButton button) const override {
        return context.colors.ink(button);
    }
};

}  // namespace lsp
