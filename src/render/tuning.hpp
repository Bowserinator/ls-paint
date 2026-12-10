#pragma once

#include <cstddef>

namespace lsp {

// Reduced pictures of the document are kept as tiles of this many pixels a side.
inline constexpr int kDisplayTileSize = 256;
inline constexpr int kOverviewEdge = kDisplayTileSize;
inline constexpr int kPreviewGutter = 1;
inline constexpr int kRenderPrefetchPixels = 128;
inline constexpr int kRenderMaxEntries = 512;
inline constexpr std::size_t kPreviewCacheBytes = 256u * 1024u * 1024u;
// Bytes of the document read in one go while tiles are generated, and the time
// one pass may spend on it: briefly while the view is being moved, so that
// moving stays smooth, and longer once it has been still for a moment.
inline constexpr std::size_t kRenderChunkBytes = 1u * 1024u * 1024u;
inline constexpr int kRenderBusyMilliseconds = 2;
inline constexpr int kRenderIdleMilliseconds = 12;
inline constexpr int kRenderStillMilliseconds = 60;
// An edit updates the tiles on the spot up to this many bytes of document;
// anything larger is caught up with over the next passes.
inline constexpr std::size_t kPreviewPatchBytes = 4u * 1024u * 1024u;

// While a stroke is under way its edits are shown as patches up to these limits
// before settling into the canvas tiles.
inline constexpr std::size_t kStrokeOverlayMaxPictures = 256;
inline constexpr std::size_t kStrokeOverlayMaxPixels = 4u * 1024u * 1024u;

}  // namespace lsp
