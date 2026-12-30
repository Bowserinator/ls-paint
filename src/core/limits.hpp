#pragma once

#include <cstddef>

#include "util/math.hpp"

namespace lsp {

inline constexpr int kDefaultCanvasWidth = 800;
inline constexpr int kDefaultCanvasHeight = 600;
// The size the image properties offer as the default.
inline constexpr int kDefaultPropertiesWidth = 2064;
inline constexpr int kDefaultPropertiesHeight = 864;
// Images larger than this are refused on load and never produced by growth.
inline constexpr int kMaxImageDimension = 16384;
inline constexpr int kMaxCanvasDimension = kMaxImageDimension;
// Pixel storage is split into bands of whole rows holding about this many
// pixels (rounded down to a power of two rows). A band is the unit that copies
// of an image share until one of them is written to.
inline constexpr std::size_t kPixelBandPixels = 1u << 20;
// Undo entries keep the changed pixels in squares of this many pixels a side.
inline constexpr int kUndoTileSize = 128;
// The preview of a shape is shown as squares of this many pixels a side, only
// where the shape was painted.
inline constexpr int kShapePreviewTileSize = 256;
// How far from a pixel the repair of the gaps between a shape's fill and
// outline looks for their colors.
inline constexpr int kGapRepairReach = 2;
inline constexpr float kCrayonHatchMinGap = 3.0f;
inline constexpr float kTouchingHatchGapRatio = 0.9f;
inline constexpr float kHatchWorkBudget = 12.0e6f;
// The blur brush computes the blurred image in squares of this many pixels a
// side, only where the brush reaches.
inline constexpr int kBlurChunkSize = 256;
// A stroke that lays down ink once per pixel tracks its coverage in squares of
// this many pixels a side, only where it has been.
inline constexpr int kCoverageChunkSize = 256;
inline constexpr std::size_t kMaxHistoryEntries = 200;
// The history also keeps a size budget, because one entry can hold a whole
// canvas.
inline constexpr std::size_t kMaxHistoryBytes = 2048u * kBytesPerMiB;

}  // namespace lsp
