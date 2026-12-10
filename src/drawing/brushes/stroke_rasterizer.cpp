#include "drawing/brushes/stroke_rasterizer.hpp"

#include <atomic>

namespace lsp {
namespace {

std::atomic<StrokeRasterizer> g_rasterizer{nullptr};

}  // namespace

void set_stroke_rasterizer(StrokeRasterizer fn) noexcept {
    g_rasterizer.store(fn, std::memory_order_release);
}

void rasterize_brush_stroke(PixelBuffer& target, const Brush& brush, Rgba8 color,
                            const SelectionMask& clip, Point2i paper_origin,
                            std::span<const Point2f> points, bool closed) {
    if (const StrokeRasterizer fn = g_rasterizer.load(std::memory_order_acquire))
        fn(target, brush, color, clip, paper_origin, points, closed);
}

}  // namespace lsp
