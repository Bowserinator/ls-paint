#pragma once

#include <array>
#include <cstddef>
#include <string_view>

#include "core/types.hpp"

namespace lsp {

inline constexpr int kDefaultCanvasWidth = 800;
inline constexpr int kDefaultCanvasHeight = 600;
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
// The blur brush computes the blurred image in squares of this many pixels a
// side, only where the brush reaches.
inline constexpr int kBlurChunkSize = 256;
// A stroke that lays down ink once per pixel tracks its coverage in squares of
// this many pixels a side, only where it has been.
inline constexpr int kCoverageChunkSize = 256;
// Reduced pictures of the document are kept as tiles of this many pixels a side.
inline constexpr int kDisplayTileSize = 256;
inline constexpr int kOverviewEdge = kDisplayTileSize;
inline constexpr int kPreviewGutter = 1;
// Smallest gap between two updates of the picture while a stroke is moving: the
// graphics card keeps up with a short one, the processor needs a longer one.
inline constexpr int kMouseMoveDebounceGpuMs = 5;
inline constexpr int kMouseMoveDebounceCpuMs = 16;
// How long after the window opens it is maximized again, when it was maximized
// when the program was closed.
inline constexpr int kRestoreMaximizeDelayMs = 40;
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
// While a stroke is under way its edits are shown as pictures laid over the
// canvas. Once they pass either limit they are settled into the canvas.
inline constexpr std::size_t kStrokeOverlayMaxPictures = 256;
inline constexpr std::size_t kStrokeOverlayMaxPixels = 4u * 1024u * 1024u;

// The application's name, which is also the name of its config folder.
inline constexpr std::string_view kAppId = "ls_paint";
inline constexpr std::size_t kBytesPerMiB = 1024u * 1024u;
inline constexpr std::size_t kMaxHistoryEntries = 200;
// The history also keeps a size budget, because one entry can hold a whole
// canvas.
inline constexpr std::size_t kMaxHistoryBytes = 2048u * kBytesPerMiB;
// The custom colors in the ribbon's palette.
inline constexpr int kCustomColorSlots = 10;
// The number of files the File menu's recent list remembers.
inline constexpr std::size_t kMaxRecentFiles = 10;
// The custom colors in the Edit Colors dialog, two rows of eight.
inline constexpr int kDialogCustomColorSlots = 16;

// Extensions of the image files the application can open.
inline constexpr std::array<std::string_view, 6> kImageExtensions{".png", ".bmp", ".jpg", ".jpeg", ".webp", ".jxl"};

inline constexpr std::array<Rgba8, 20> kDefaultPalette{{
    {0, 0, 0},       {120, 120, 120}, {130, 0, 0},     {255, 0, 0},     {255, 98, 0},
    {255, 225, 0},   {0, 156, 42},    {0, 119, 255},   {0, 3, 207},     {134, 0, 207},
    {255, 255, 255}, {200, 200, 200}, {156, 88, 0},    {255, 117, 117}, {255, 194, 64},
    {255, 219, 140}, {94, 255, 100},  {171, 209, 255}, {102, 94, 255},  {153, 94, 255},
}};

}  // namespace lsp
