#pragma once

#include <array>
#include <cstddef>
#include <string_view>

#include "core/limits.hpp"
#include "util/types.hpp"

namespace lsp {

// Smallest gap between two updates of the picture while a stroke is moving: the
// graphics card keeps up with a short one, the processor needs a longer one.
// How long after the window opens it is maximized again, when it was maximized
// when the program was closed.
inline constexpr int kRestoreMaximizeDelayMs = 40;
// The custom colors in the ribbon's palette.
inline constexpr int kCustomColorSlots = 10;
// The number of files the File menu's recent list remembers.
inline constexpr std::size_t kMaxRecentFiles = 10;
// The largest tool size brought back from the last run. Anything wider than the
// largest canvas is taken to be damaged.
inline constexpr int kMaxRestoredToolSize = kMaxImageDimension;
// The custom colors in the Edit Colors dialog, two rows of eight.
inline constexpr int kDialogCustomColorSlots = 16;
// Extensions of the image files the application can open.

// The preset colors of the ribbon's palette.
inline constexpr std::array<Rgba8, 20> kDefaultPalette{{
    {0, 0, 0},       {127, 127, 127}, {136, 0, 21},    {237, 28, 36},   {255, 127, 39},
    {255, 242, 0},   {34, 177, 76},   {0, 162, 232},   {63, 72, 204},   {163, 73, 164},
    {255, 255, 255}, {195, 195, 195}, {185, 122, 87},  {255, 174, 201}, {255, 201, 14},
    {239, 228, 176}, {181, 230, 29},  {153, 217, 234}, {112, 146, 190}, {200, 191, 231},
}};

// The preset colors when the material design palette is chosen.
inline constexpr std::array<Rgba8, 20> kMaterialPalette{{
    {0, 0, 0},       {120, 120, 120}, {130, 0, 0},     {255, 0, 0},     {255, 98, 0},
    {255, 225, 0},   {0, 156, 42},    {0, 119, 255},   {0, 3, 207},     {134, 0, 207},
    {255, 255, 255}, {200, 200, 200}, {156, 88, 0},    {255, 117, 117}, {255, 194, 64},
    {255, 219, 140}, {94, 255, 100},  {171, 209, 255}, {102, 94, 255},  {153, 94, 255},
}};

}  // namespace lsp
