#pragma once

#include "core/pixel_buffer.hpp"

namespace lsp {

// The pixel as it looks over an opaque background.
[[nodiscard]] Rgba8 over_background(Rgba8 pixel, Rgba8 background);

// Whether any pixel is not fully opaque.
[[nodiscard]] bool has_transparency(const PixelBuffer& source);

// Composites translucent pixels over an opaque background.
[[nodiscard]] PixelBuffer flatten_to_opaque(const PixelBuffer& source, Rgba8 background = kWhite);

// The picture a block of tightly packed RGBA8 rows holds.
[[nodiscard]] PixelBuffer pixels_from_rgba(const std::uint8_t* bytes, int width, int height);

}  // namespace lsp
