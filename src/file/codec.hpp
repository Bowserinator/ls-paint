#pragma once

#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

#include "core/pixel_buffer.hpp"
#include "util/error.hpp"

namespace lsp {

// One way of writing a picture as bytes.
class Codec {
public:
    virtual ~Codec() = default;

    // What the file dialogs call the format.
    [[nodiscard]] virtual std::string_view display_name() const = 0;
    // Lower case, with the dot. The first is the one new files are given.
    [[nodiscard]] virtual std::span<const std::string_view> extensions() const = 0;

    // Whether the bytes, of which only the first few are looked at, start like
    // this format.
    [[nodiscard]] virtual bool recognizes(std::span<const std::uint8_t> head) const = 0;
    // The picture as straight RGBA8.
    [[nodiscard]] virtual Result<PixelBuffer> decode(std::span<const std::uint8_t> bytes) const = 0;

    [[nodiscard]] virtual bool can_encode() const { return false; }
    // Whether encoding keeps the alpha channel. Otherwise the picture is
    // flattened onto white first.
    [[nodiscard]] virtual bool keeps_alpha() const { return false; }
    [[nodiscard]] virtual Result<std::vector<std::uint8_t>> encode(const PixelBuffer&) const {
        return fail(ErrorCode::Unsupported, "This format cannot be written");
    }
};

}  // namespace lsp
