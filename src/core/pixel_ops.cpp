#include "core/pixel_ops.hpp"

#include <cmath>
#include <cstring>
#include <span>

#include "util/math.hpp"

namespace lsp {

Rgba8 over_background(Rgba8 pixel, Rgba8 background) {
    const float alpha = unit_from_byte(pixel.a);
    const auto mix = [alpha](std::uint8_t top, std::uint8_t bottom) {
        return static_cast<std::uint8_t>(std::lround(top * alpha + bottom * (1.0f - alpha)));
    };
    return {mix(pixel.r, background.r), mix(pixel.g, background.g), mix(pixel.b, background.b), kChannelMax};
}

bool has_transparency(const PixelBuffer& source) {
    for (int y = 0; y < source.height(); ++y) {
        for (const Rgba8& pixel : source.row(y)) {
            if (pixel.a != kChannelMax) return true;
        }
    }
    return false;
}

PixelBuffer flatten_to_opaque(const PixelBuffer& source, Rgba8 background) {
    PixelBuffer result(source.width(), source.height());
    for (int y = 0; y < source.height(); ++y) {
        const std::span<const Rgba8> pixels = source.row(y);
        const std::span<Rgba8> out = result.row(y);
        for (std::size_t x = 0; x < pixels.size(); ++x) out[x] = over_background(pixels[x], background);
    }
    return result;
}

PixelBuffer pixels_from_rgba(const std::uint8_t* bytes, int width, int height) {
    PixelBuffer pixels(width, height);
    const std::size_t row_bytes = static_cast<std::size_t>(width) * sizeof(Rgba8);
    for (int y = 0; y < height; ++y)
        std::memcpy(pixels.row(y).data(), bytes + static_cast<std::size_t>(y) * row_bytes, row_bytes);
    return pixels;
}

}  // namespace lsp
