#pragma once

#include <cstdint>
#include <optional>
#include <vector>

#include "drawing/brushes/brush.hpp"
#include "drawing/brushes/brush_planner.hpp"
#include "core/pixel_buffer.hpp"
#include "drawing/selection/selection_mask.hpp"

namespace lsp {
void register_cpu_stroke_rasterizer() noexcept;
}  // namespace lsp

namespace lsp {

// Lays a brush stroke down on the processor, pixel by pixel.
class BrushEngine {
public:
    BrushEngine(const Brush& brush, Rgba8 color, const SelectionMask& selection,
                const PixelBuffer* source = nullptr, bool erase = false)
        : m_brush(brush), m_selection(selection), m_source(source), m_planner(brush, color), m_erase(erase) {}

    void set_paper_origin(Point2i origin) noexcept { m_paper_origin = origin; }
    // Limits the ink to pixels of exactly this color, when one is given.
    void paint_only_over(std::optional<Rgba8> color) noexcept { m_only_over = color; }

    RectI stroke_to(PixelBuffer& target, Point2f to);

    // Ends the stroke. A stroke that never travelled far enough to show its
    // direction still leaves a mark.
    RectI finish(PixelBuffer& target);

private:
    // Prepares whatever the sampled kind reads for the whole stroke.
    void prepare_source();

    // Makes sure the blurred image is available over `area`.
    void ensure_blurred(RectI area);
    [[nodiscard]] const Rgba8& blurred_at(int x, int y) const;
    // The ink already laid at a pixel of a canvas `width` by `height`.
    [[nodiscard]] std::uint8_t& coverage_at(int x, int y, int width, int height);

    // Whether the colours a tip picks up come from the layer as the stroke
    // began, rather than from what the stroke has painted since.
    [[nodiscard]] bool picks_from_source(const PixelBuffer& target) const noexcept;

    // Lays the planned stamp on `target`.
    RectI stamp(PixelBuffer& target, const StampPlan& plan);

    Brush m_brush;
    const SelectionMask& m_selection;
    const PixelBuffer* m_source = nullptr;  // the layer as the stroke began
    std::vector<PixelBuffer> m_blurred;     // what the blur type samples, by chunk
    int m_blurred_columns = 0;
    bool m_source_ready = false;
    BrushPlanner m_planner;
    bool m_erase = false;
    std::optional<Rgba8> m_only_over;
    Point2i m_paper_origin{0, 0};
    // How much ink this stroke has laid on each pixel, by chunk.
    std::vector<std::vector<std::uint8_t>> m_coverage;
    int m_coverage_columns = 0;
    int m_coverage_rows = 0;
};

}  // namespace lsp
