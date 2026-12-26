#pragma once

#include "drawing/tools/brush_stroke_tool.hpp"
#include "drawing/tools/tool_context.hpp"

namespace lsp {

// The primary button erases. The secondary button replaces the primary color
// with the secondary one and leaves every other color alone.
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
    bool erases(ToolContext& context, PointerButton button) const override {
        return button == PointerButton::Primary && context.document.transparent_background();
    }
    std::optional<Rgba8> paints_only_over(ToolContext& context, PointerButton button) const override {
        if (button != PointerButton::Secondary) return std::nullopt;
        return context.colors.ink(PointerButton::Primary);
    }
};

}  // namespace lsp
