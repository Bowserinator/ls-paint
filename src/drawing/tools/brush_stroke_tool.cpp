#include "drawing/tools/brush_stroke_tool.hpp"

#include <cmath>
#include <utility>
#include <vector>

#include "drawing/tools/tool_context.hpp"

namespace lsp {

void BrushStrokeTool::on_pointer_down(ToolContext& context, Point2f position, PointerButton button) {
    if (m_recorder) return;
    m_recorder.emplace(context.document);
    PaintPort& canvas = context.document.paint();
    canvas.begin_stroke({context.brush, stroke_color(context, button), &context.document.selection(),
                         erases(context, button), paints_only_over(context, button)});
    m_points = {position, position};
    m_has_previous = false;
    canvas.stroke_to(position);
}

void BrushStrokeTool::on_pointer_move(ToolContext& context, Point2f position) {
    if (!m_recorder || distance(m_points[1], position) < 1e-4f) return;
    const Point2f start = m_points[1];
    const Point2f before =
        m_has_previous ? m_points[0] : Point2f{2 * start.x - position.x, 2 * start.y - position.y};
    draw_curve(context, before, start, position);
    m_points = {start, position};
    m_has_previous = true;
}

void BrushStrokeTool::draw_curve(ToolContext& context, Point2f p0, Point2f p1, Point2f p2) {
    // The next sample is not known yet, so the curve leaves p2 straight on.
    const Point2f next{2 * p2.x - p1.x, 2 * p2.y - p1.y};
    const float t0 = std::sqrt(distance(p0, p1));
    const float t1 = std::sqrt(distance(p1, p2));
    const float t2 = std::sqrt(distance(p2, next));
    // Centripetal Catmull–Rom avoids loops when input samples are unevenly spaced.
    const auto controls = [&](float a, float b, float c, float d) {
        const float start = t1 * ((b - a) / t0 - (c - a) / (t0 + t1)) + c - b;
        const float end = t1 * ((d - c) / t2 - (d - b) / (t1 + t2)) + c - b;
        return std::pair{b + start / 3, c - end / 3};
    };
    const auto [x1, x2] = controls(p0.x, p1.x, p2.x, next.x);
    const auto [y1, y2] = controls(p0.y, p1.y, p2.y, next.y);
    std::vector<Point2f> points;
    const auto flatten = [&](auto&& self, Point2f a, Point2f b, Point2f c, Point2f d, int depth) -> void {
        const Point2f one_third{(2 * a.x + d.x) / 3, (2 * a.y + d.y) / 3};
        const Point2f two_thirds{(a.x + 2 * d.x) / 3, (a.y + 2 * d.y) / 3};
        if (depth == 10 || (distance(b, one_third) <= 0.25f && distance(c, two_thirds) <= 0.25f)) {
            points.push_back(d);
            return;
        }
        const Point2f ab = midpoint(a, b), bc = midpoint(b, c), cd = midpoint(c, d);
        const Point2f abc = midpoint(ab, bc), bcd = midpoint(bc, cd);
        const Point2f middle = midpoint(abc, bcd);
        self(self, a, ab, abc, middle, depth + 1);
        self(self, middle, bcd, cd, d, depth + 1);
    };
    flatten(flatten, p1, {x1, y1}, {x2, y2}, p2, 0);
    context.document.paint().stroke_path(points);
}

void BrushStrokeTool::on_pointer_up(ToolContext& context, Point2f position) {
    if (!m_recorder) return;
    on_pointer_move(context, position);
    context.document.paint().end_stroke();
    m_recorder->commit(context.history);
    m_recorder.reset();
}

bool BrushStrokeTool::on_cancel(ToolContext& context) {
    if (!m_recorder) return false;
    context.document.paint().cancel_stroke();
    m_recorder.reset();
    return true;
}

}  // namespace lsp
