#pragma once

#include <span>

#include "drawing/brushes/brush.hpp"
#include "core/pixel_buffer.hpp"
#include "drawing/selection/selection_mask.hpp"
#include "util/types.hpp"

namespace lsp {

using StrokeRasterizer = void (*)(PixelBuffer& target, const Brush& brush, Rgba8 color,
                                  const SelectionMask& clip, Point2i paper_origin,
                                  std::span<const Point2f> points, bool closed);

// Registers the active stroke rasterizer used for brush-textured shapes.
void set_stroke_rasterizer(StrokeRasterizer fn) noexcept;

void rasterize_brush_stroke(PixelBuffer& target, const Brush& brush, Rgba8 color,
                            const SelectionMask& clip, Point2i paper_origin,
                            std::span<const Point2f> points, bool closed);

}  // namespace lsp
