#pragma once

#include <cstdint>
#include <optional>
#include <span>

#include "core/pixel_buffer.hpp"

namespace lsp {

// The picture a JPEG file holds, or nothing when the file is not one this
// decoder can read.
[[nodiscard]] std::optional<PixelBuffer> decode_jpeg(std::span<const std::uint8_t> bytes);

}  // namespace lsp
