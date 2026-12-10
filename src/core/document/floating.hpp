#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

#include "core/pixel_buffer.hpp"
#include "util/types.hpp"

namespace lsp {

// The pixels under a selection plus the mask that shaped them, in region-local
// coordinates so the same block can be pasted anywhere on the canvas.
struct ClipboardContent {
    int width = 0;
    int height = 0;
    std::vector<std::uint8_t> mask;  // width * height entries, 1 = selected
    PixelBuffer pixels;               // width * height

    [[nodiscard]] bool empty() const noexcept { return width <= 0 || height <= 0; }
};

// The selection's contents while they float above the layer. Rotate, flip,
// move and resize only transform this copy, so the layer underneath is
// unchanged until the selection is committed.
struct FloatingContents {
    PixelBuffer content;                    // pixels, laid out for `position`
    RectI position;                         // document rect `content` sits in
    std::vector<std::uint8_t> mask;         // position.width * position.height, 1 = selected
    RectI origin;                           // document rect the contents were lifted from
    std::vector<std::uint8_t> origin_mask;  // origin.width * origin.height, 1 = lifted
    Rgba8 fill;                             // background color shown at `origin`

    // A run of turns shares these: the box the run started from, and how far
    // it has turned since. Every turn squares the contents up with that box
    // first, so a run of turns lands where one turn of its total angle would.
    RectI turn_bounds;
    float rotation = 0.0f;  // degrees in [-180, 180), clockwise, about `turn_bounds`

    // The contents at their last full-resolution state: as lifted, or as left
    // by a rotate/flip. Rescaling samples from here rather than from
    // `content`, so squashing a selection and stretching it back restores the
    // original pixels instead of magnifying the already-thinned copy.
    PixelBuffer source;
    std::vector<std::uint8_t> source_mask;

    [[nodiscard]] bool empty() const noexcept { return content.width() <= 0; }

    [[nodiscard]] std::size_t memory_bytes() const noexcept {
        return content.storage_bytes() + source.storage_bytes() + mask.size() + origin_mask.size() +
               source_mask.size();
    }

    friend bool operator==(const FloatingContents&, const FloatingContents&) = default;
};

}  // namespace lsp
