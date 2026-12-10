#pragma once

#include "drawing/tools/tool.hpp"

namespace lsp {

class DropperTool final : public ITool {
public:
    [[nodiscard]] ToolDescriptor descriptor() const noexcept override {
        return {ToolId::Dropper, "dropper", false, true, false};
    }
    void on_pointer_down(ToolContext& context, Point2f position, PointerButton button) override;
};

}  // namespace lsp
