#pragma once

#include "drawing/brushes/brush.hpp"
#include "core/canvas_document.hpp"
#include "drawing/history/commands/selection_edit_command.hpp"
#include "drawing/history/history_stack.hpp"
#include "drawing/tools/tool.hpp"
#include "drawing/tools/tool_options.hpp"

namespace lsp {

struct ColorPair {
    Rgba8 primary{0, 0, 0};
    Rgba8 secondary = kWhite;

    [[nodiscard]] Rgba8& for_button(PointerButton button) noexcept {
        return button == PointerButton::Primary ? primary : secondary;
    }

    [[nodiscard]] const Rgba8& for_button(PointerButton button) const noexcept {
        return button == PointerButton::Primary ? primary : secondary;
    }

    [[nodiscard]] Rgba8 ink(PointerButton button) const noexcept {
        Rgba8 color = for_button(button);
        color.a = kChannelMax;
        return color;
    }

    [[nodiscard]] Rgba8 other_ink(PointerButton button) const noexcept {
        return ink(button == PointerButton::Primary ? PointerButton::Secondary : PointerButton::Primary);
    }
};

// Domain context handed to tools during input handling.
struct ToolContext {
    CanvasDocument& document;
    HistoryStack& history;
    const Brush& brush;
    ColorPair& colors;
    const SelectionShape& shape;
    ShapeOptions& shape_options;
    TextOptions& text_options;
    bool shift = false;
    float zoom = 1.0f;

    [[nodiscard]] Rgba8 vacated_fill() const noexcept {
        return document.vacated(colors.ink(PointerButton::Secondary));
    }

    void commit_selection() {
        if (!document.floating()) return;
        const RectI area = contents_footprint(document.floating()).intersected(document.bounds());
        PixelBuffer block = area.empty() ? PixelBuffer{} : document.read_block(area);
        SelectionEdit edit = commit_contents(block, {area.x, area.y}, document.selection(), document.floating(),
                                             document.transparent_color());
        if (edit.empty()) return;
        if (!edit.region.empty()) document.write_block({area.x, area.y}, block);
        document.mark_dirty(area.empty() ? document.bounds() : area);
        history.push(make_selection_edit(std::move(edit)));
    }
};

}  // namespace lsp
