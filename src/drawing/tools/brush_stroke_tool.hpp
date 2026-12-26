#pragma once

#include <array>
#include <optional>

#include "drawing/tools/stroke_recorder.hpp"
#include "drawing/tools/tool.hpp"

namespace lsp {

class BrushStrokeTool : public ITool {
public:
    void on_pointer_down(ToolContext& context, Point2f position, PointerButton button) override;
    void on_pointer_move(ToolContext& context, Point2f position) override;
    void on_pointer_up(ToolContext& context, Point2f position) override;
    bool on_cancel(ToolContext& context) override;

protected:
    virtual Rgba8 stroke_color(ToolContext& context, PointerButton button) const = 0;
    // Whether the stroke takes the canvas' alpha away instead of painting.
    virtual bool erases(ToolContext&, PointerButton) const { return false; }
    // The only color the stroke may paint over, when it is limited to one.
    virtual std::optional<Rgba8> paints_only_over(ToolContext&, PointerButton) const { return std::nullopt; }

private:
    // Inks the curve from `from` to `to`, entering `from` along the direction
    // given by `before`.
    void draw_curve(ToolContext& context, Point2f before, Point2f from, Point2f to);

    // The last two points the stroke has reached, oldest first.
    std::array<Point2f, 2> m_points{};
    bool m_has_previous = false;
    std::optional<StrokeRecorder> m_recorder;
};

}  // namespace lsp
