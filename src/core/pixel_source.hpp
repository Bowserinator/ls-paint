#pragma once

#include "core/pixel_buffer.hpp"
#include "core/types.hpp"

namespace lsp {

// A picture that is read a part at a time, so that whoever shows it never needs
// the whole of it in memory.
class PixelSource {
public:
    virtual ~PixelSource() = default;

    [[nodiscard]] virtual RectI bounds() const = 0;
    // The pixels of `region`, clipped to the picture.
    [[nodiscard]] virtual PixelBuffer read(RectI region) const = 0;
    // `area` with each block of `factor` by `factor` pixels averaged to one,
    // colour weighted by alpha. Empty when the source can do no better than
    // reading the pixels and averaging them.
    [[nodiscard]] virtual PixelBuffer read_reduced(RectI /*area*/, int /*factor*/) const { return {}; }
};

// A picture that is already in memory.
class BufferSource final : public PixelSource {
public:
    explicit BufferSource(const PixelBuffer& pixels) : m_pixels(pixels) {}

    [[nodiscard]] RectI bounds() const override { return m_pixels.bounds(); }
    [[nodiscard]] PixelBuffer read(RectI region) const override {
        return m_pixels.copy_region(region.intersected(m_pixels.bounds()));
    }

private:
    const PixelBuffer& m_pixels;
};

}  // namespace lsp
