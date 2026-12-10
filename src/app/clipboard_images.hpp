#pragma once

#include <cstring>

#include "core/pixel_buffer.hpp"
#include "core/pixel_ops.hpp"
#include "platform/clipboard.hpp"

namespace lsp {

[[nodiscard]] inline ClipboardImage clipboard_image_from(const PixelBuffer& pixels) {
    ClipboardImage image{pixels.width(), pixels.height(), {}};
    image.rgba.resize(static_cast<std::size_t>(pixels.width()) * pixels.height() * sizeof(Rgba8));
    const std::size_t row_bytes = static_cast<std::size_t>(pixels.width()) * sizeof(Rgba8);
    for (int y = 0; y < pixels.height(); ++y)
        std::memcpy(image.rgba.data() + static_cast<std::size_t>(y) * row_bytes, pixels.row(y).data(), row_bytes);
    return image;
}

[[nodiscard]] inline PixelBuffer pixels_from_clipboard(const ClipboardImage& image) {
    return pixels_from_rgba(image.rgba.data(), image.width, image.height);
}

}  // namespace lsp
