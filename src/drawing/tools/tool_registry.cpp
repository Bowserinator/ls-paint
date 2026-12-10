#include "drawing/tools/tool_registry.hpp"

#include "drawing/tools/brush_tool.hpp"
#include "drawing/tools/dropper_tool.hpp"
#include "drawing/tools/eraser_tool.hpp"
#include "drawing/tools/fill_tool.hpp"
#include "drawing/tools/pencil_tool.hpp"
#include "drawing/tools/selection_tool.hpp"
#include "drawing/tools/shape_tool.hpp"
#include "drawing/tools/text_tool.hpp"

namespace lsp {

ToolRegistry::ToolRegistry() {
    m_tools.emplace(ToolId::Pencil, std::make_unique<PencilTool>());
    m_tools.emplace(ToolId::Brush, std::make_unique<BrushTool>());
    m_tools.emplace(ToolId::Eraser, std::make_unique<EraserTool>());
    m_tools.emplace(ToolId::Fill, std::make_unique<FillTool>());
    {
        auto shape = std::make_unique<ShapeTool>();
        m_shape = shape.get();
        m_tools.emplace(ToolId::Shape, std::move(shape));
    }
    {
        auto text = std::make_unique<TextTool>();
        m_text = text.get();
        m_tools.emplace(ToolId::Text, std::move(text));
    }
    m_tools.emplace(ToolId::Dropper, std::make_unique<DropperTool>());
    {
        auto selection = std::make_unique<SelectionTool>();
        m_selection = selection.get();
        m_tools.emplace(ToolId::Selection, std::move(selection));
    }
}

ITool* ToolRegistry::find(ToolId id) const {
    const auto it = m_tools.find(id);
    return it == m_tools.end() ? nullptr : it->second.get();
}

std::optional<ToolDescriptor> ToolRegistry::describe(ToolId id) const {
    const ITool* tool = find(id);
    if (tool == nullptr) return std::nullopt;
    return tool->descriptor();
}

std::vector<ToolDescriptor> ToolRegistry::descriptors() const {
    std::vector<ToolDescriptor> out;
    out.reserve(m_tools.size());
    for (const auto& [id, tool] : m_tools) {
        (void)id;
        out.push_back(tool->descriptor());
    }
    return out;
}

}  // namespace lsp
