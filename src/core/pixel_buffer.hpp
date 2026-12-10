#pragma once

#include <bit>
#include <cassert>
#include <cstddef>
#include <initializer_list>
#include <memory>
#include <span>
#include <vector>

#include "util/types.hpp"
#include "util/math.hpp"

namespace lsp {

// A grid of pixels. Copying a buffer is cheap: copies share their pixels until
// one of them is written to.
//
// Spans handed out by row() stay valid only until the buffer is copied or
// assigned.
class PixelBuffer {
public:
    // Storage for a run of whole rows, shared between copies.
    using Band = std::shared_ptr<std::vector<Rgba8>>;

    PixelBuffer() = default;
    PixelBuffer(int width, int height, Rgba8 fill = kTransparent);
    // A picture whose pixels are not set to anything in particular, and are
    // opaque black when read: the caller writes every one of them.
    [[nodiscard]] static PixelBuffer allocated(int width, int height);

    [[nodiscard]] int width() const noexcept { return m_width; }
    [[nodiscard]] int height() const noexcept { return m_height; }
    [[nodiscard]] RectI bounds() const noexcept { return {0, 0, m_width, m_height}; }

    [[nodiscard]] bool contains(int x, int y) const noexcept {
        return x >= 0 && y >= 0 && x < m_width && y < m_height;
    }

    // Rows are copied on first write after a copy of the buffer was made. That
    // is not synchronised: nothing may write to a buffer while another thread
    // copies or reads it, so callers share a buffer across threads only under
    // the document mutex.
    [[nodiscard]] std::span<Rgba8> row(int y) {
        assert(y >= 0 && y < m_height);
        Band& band = m_bands[static_cast<std::size_t>(y) >> m_band_shift];
        if (band.use_count() > 1) band = std::make_shared<std::vector<Rgba8>>(*band);
        return {band->data() + row_offset(y), static_cast<std::size_t>(m_width)};
    }

    [[nodiscard]] std::span<const Rgba8> row(int y) const {
        assert(y >= 0 && y < m_height);
        const Band& band = m_bands[static_cast<std::size_t>(y) >> m_band_shift];
        return {band->data() + row_offset(y), static_cast<std::size_t>(m_width)};
    }

    [[nodiscard]] Rgba8& at(int x, int y) {
        assert(x >= 0 && x < m_width);
        return row(y)[static_cast<std::size_t>(x)];
    }
    [[nodiscard]] const Rgba8& at(int x, int y) const {
        assert(x >= 0 && x < m_width);
        return row(y)[static_cast<std::size_t>(x)];
    }

    friend bool operator==(const PixelBuffer& a, const PixelBuffer& b);

    [[nodiscard]] PixelBuffer copy_region(RectI region) const;
    void blit(int x, int y, const PixelBuffer& source);
    // Copies `region` from a buffer of the same size.
    void copy_region_from(const PixelBuffer& source, RectI region);
    // Whether row `y` of both buffers is known to hold the same pixels without
    // looking at them.
    [[nodiscard]] bool row_shared_with(const PixelBuffer& other, int y) const noexcept;
    // The pixels of `region` as one row-major block.
    [[nodiscard]] std::vector<Rgba8> contiguous_copy(RectI region) const;
    // Bytes of pixel storage the buffer references.
    [[nodiscard]] std::size_t storage_bytes() const noexcept;
    // Bytes of pixel storage the buffer references that none of `others` does.
    [[nodiscard]] std::size_t storage_bytes_excluding(std::initializer_list<const PixelBuffer*> others) const noexcept;

    // The bands of rows the pixels are stored in, top to bottom. Buffers of the
    // same size always split their rows the same way.
    [[nodiscard]] int band_count() const noexcept { return static_cast<int>(m_bands.size()); }
    // The rows band `index` holds.
    [[nodiscard]] RectI band_rows(int index) const noexcept;
    [[nodiscard]] const Band& band(int index) const { return m_bands[static_cast<std::size_t>(index)]; }
    // Makes band `index` of this buffer another view of `band`, which must come
    // from a buffer of the same size.
    void set_band(int index, Band band) { m_bands[static_cast<std::size_t>(index)] = std::move(band); }

    [[nodiscard]] PixelBuffer rotated_90_cw() const;
    [[nodiscard]] PixelBuffer rotated_90_ccw() const;
    [[nodiscard]] PixelBuffer rotated_180() const;
    [[nodiscard]] PixelBuffer flipped_horizontal() const;
    [[nodiscard]] PixelBuffer flipped_vertical() const;

    // The picture stretched or squashed to the given size, each pixel taken
    // from the single source pixel it falls on.
    [[nodiscard]] PixelBuffer scaled(int width, int height) const;
    // The picture sheared by `degrees`, positive leaning to the right (or
    // downward). The result grows by the room the lean needs, and the corners it
    // leaves uncovered take `fill`.
    // The shears give an empty picture when the result would pass the largest
    // canvas. Angles are kept short of a right angle.
    [[nodiscard]] PixelBuffer skewed_horizontal(float degrees, Rgba8 fill) const;
    [[nodiscard]] PixelBuffer skewed_vertical(float degrees, Rgba8 fill) const;

private:
    // Gives every band storage of its own, with nothing in it worth keeping.
    void allocate_all_bands();
    // The transpose behind both 90 degree turns. Source row `y` lands in column
    // `column_of(y)` of the result, and result row `r` reads source column
    // `source_x_of(r)`.
    template <typename ColumnFn, typename SourceXFn>
    [[nodiscard]] PixelBuffer transposed(ColumnFn column_of, SourceXFn source_x_of) const;

    [[nodiscard]] std::size_t row_offset(int y) const noexcept {
        return (static_cast<std::size_t>(y) & m_band_mask) * static_cast<std::size_t>(m_width);
    }

    int m_width = 0;
    int m_height = 0;
    unsigned m_band_shift = 0;
    std::size_t m_band_mask = 0;
    std::vector<Band> m_bands;
};

}  // namespace lsp
