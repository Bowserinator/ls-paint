#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

#include "io/document_io.hpp"

namespace lsp {

// Whether the bytes start like a WebP file.
[[nodiscard]] bool is_webp(const std::uint8_t* data, std::size_t size);
// Decodes a WebP image to straight RGBA8. An animation gives its first frame.
[[nodiscard]] LoadResult decode_webp(const std::uint8_t* data, std::size_t size);

// Whether the bytes start like a JPEG XL file.
[[nodiscard]] bool is_jxl(const std::uint8_t* data, std::size_t size);
// Decodes a JPEG XL image to straight RGBA8. An animation gives its first frame.
[[nodiscard]] LoadResult decode_jxl(const std::uint8_t* data, std::size_t size);

// The picture a block of tightly packed RGBA8 rows holds.
[[nodiscard]] inline PixelBuffer pixels_from_rgba(const std::uint8_t* bytes, int width, int height) {
    PixelBuffer pixels(width, height);
    const std::size_t row_bytes = static_cast<std::size_t>(width) * sizeof(Rgba8);
    for (int y = 0; y < height; ++y)
        std::memcpy(pixels.row(y).data(), bytes + static_cast<std::size_t>(y) * row_bytes, row_bytes);
    return pixels;
}

}  // namespace lsp
