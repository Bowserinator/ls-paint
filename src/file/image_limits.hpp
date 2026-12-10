#pragma once

#include "core/limits.hpp"

namespace lsp {

// Whether a picture of this size may be read.
[[nodiscard]] constexpr bool within_image_limit(long long width, long long height) noexcept {
    return width > 0 && height > 0 && width <= kMaxImageDimension && height <= kMaxImageDimension;
}

}  // namespace lsp
