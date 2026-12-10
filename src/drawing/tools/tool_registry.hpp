#pragma once

#include <memory>
#include <optional>
#include <unordered_map>
#include <vector>

#include "drawing/tools/tool.hpp"

namespace lsp {

class SelectionTool;
class ShapeTool;
class TextTool;

// Owns one instance of every canvas tool and exposes their metadata.
class ToolRegistry {
public:
    ToolRegistry();

    [[nodiscard]] ITool* find(ToolId id) const;
    [[nodiscard]] std::optional<ToolDescriptor> describe(ToolId id) const;
    [[nodiscard]] std::vector<ToolDescriptor> descriptors() const;

    [[nodiscard]] SelectionTool* selection_tool() const noexcept { return m_selection; }
    [[nodiscard]] ShapeTool* shape_tool() const noexcept { return m_shape; }
    [[nodiscard]] TextTool* text_tool() const noexcept { return m_text; }

private:
    std::unordered_map<ToolId, std::unique_ptr<ITool>> m_tools;
    SelectionTool* m_selection = nullptr;
    ShapeTool* m_shape = nullptr;
    TextTool* m_text = nullptr;
};

}  // namespace lsp
