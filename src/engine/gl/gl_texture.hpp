#pragma once

#include <cstddef>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "core/pixel_buffer.hpp"
#include "util/types.hpp"
#include "engine/gl/gl_context.hpp"

namespace lsp::gl {

// A picture held by the graphics card. Its rows run top to bottom like a
// PixelBuffer's, and its pixels are the same straight-alpha bytes. Regions
// that reach past the picture are clipped to it.
class GlTexture;

// A read of part of a picture that has been started and not yet collected. The
// card works it out alongside whatever is drawn next, and the pixels are the
// picture's as they stood when the read was started.
class PendingRead {
public:
    ~PendingRead();
    PendingRead(const PendingRead&) = delete;
    PendingRead& operator=(const PendingRead&) = delete;

    [[nodiscard]] RectI area() const noexcept { return m_area; }

    // Waits for the read to finish and returns the pixels. Empty when it failed.
    [[nodiscard]] PixelBuffer take();

private:
    friend class GlTexture;

    PendingRead(GlContext& context, RectI area) : m_context(context), m_area(area) {}

    GlContext& m_context;
    RectI m_area;
    unsigned int m_buffer = 0;
    std::ptrdiff_t m_capacity = 0;
    Sync m_sync = nullptr;
};

// A batched read of multiple regions from a picture that has been started and
// not yet collected.
class PendingRegionRead {
public:
    ~PendingRegionRead();
    PendingRegionRead(const PendingRegionRead&) = delete;
    PendingRegionRead& operator=(const PendingRegionRead&) = delete;

    [[nodiscard]] std::span<const RectI> areas() const noexcept { return m_areas; }
    [[nodiscard]] std::vector<PixelBuffer> take();

private:
    friend class GlTexture;

    struct Strip {
        RectI area;
        unsigned int buffer = 0;
        std::ptrdiff_t capacity = 0;
        std::ptrdiff_t bytes = 0;
    };

    struct PackedItem {
        std::size_t index = 0;
        RectI area;
        std::ptrdiff_t offset = 0;
    };

    struct PackedChunk {
        unsigned int buffer = 0;
        std::ptrdiff_t capacity = 0;
        std::ptrdiff_t bytes = 0;
        std::vector<PackedItem> items;
    };

    explicit PendingRegionRead(GlContext& context) : m_context(context) {}

    GlContext& m_context;
    std::vector<RectI> m_areas;
    std::vector<bool> m_valid;
    bool m_dense = false;
    std::vector<Strip> m_strips;
    std::vector<PackedChunk> m_chunks;
    Sync m_sync = nullptr;
};

class GlTexture {
public:
    enum class Format { Rgba8, R8 };

    // Returns null and sets `error` when the picture cannot be allocated.
    [[nodiscard]] static std::unique_ptr<GlTexture> create(GlContext& context, int width, int height,
                                                           Rgba8 fill, std::string* error = nullptr,
                                                           Format format = Format::Rgba8);
    [[nodiscard]] static std::unique_ptr<GlTexture> create_uninitialized(GlContext& context, int width, int height,
                                                                         std::string* error = nullptr,
                                                                         Format format = Format::Rgba8);
    ~GlTexture();
    GlTexture(const GlTexture&) = delete;
    GlTexture& operator=(const GlTexture&) = delete;

    [[nodiscard]] int width() const noexcept { return m_width; }
    [[nodiscard]] int height() const noexcept { return m_height; }
    [[nodiscard]] Format format() const noexcept { return m_format; }
    [[nodiscard]] std::size_t bytes_per_pixel() const noexcept { return m_format == Format::R8 ? 1u : 4u; }
    [[nodiscard]] RectI bounds() const noexcept { return {0, 0, m_width, m_height}; }
    [[nodiscard]] unsigned int id() const noexcept { return m_id; }

    // Each of these returns false when OpenGL reports a failure.
    bool clear(RectI region, Rgba8 color);
    // Puts `pixels` on the picture with its top left corner at the region's.
    bool upload(RectI region, const PixelBuffer& pixels);
    bool upload_regions(std::span<const RectI> regions, std::span<const PixelBuffer> sources);
    bool upload_r8(RectI region, std::span<const std::uint8_t> cells, int row_stride = 0);
    // Copies `region` of `source` to `destination`. The two must be different
    // pictures.
    bool copy_from(const GlTexture& source, RectI region, Point2i destination);
    // Gives the picture a new size. What was there stays where it was, and any
    // new area takes `fill`. A failure leaves the picture as it was.
    bool resize(int width, int height, Rgba8 fill);

    // The pixels of `region`. Empty when the read fails.
    [[nodiscard]] PixelBuffer read(RectI region) const;
    [[nodiscard]] std::vector<PixelBuffer> read_regions(std::span<const RectI> regions) const;
    // Starts reading `region` without waiting for it. Null when the read cannot
    // be started.
    [[nodiscard]] std::unique_ptr<PendingRead> read_async(RectI region) const;
    [[nodiscard]] std::unique_ptr<PendingRegionRead> read_regions_async(std::span<const RectI> regions) const;

    // Makes the picture what drawing commands write to, with the viewport over
    // all of it, until release_target(). The caller holds the context for
    // that whole time. Returns false when the picture cannot be drawn to.
    [[nodiscard]] bool bind_target();
    void release_target();

private:
    explicit GlTexture(GlContext& context, Format format = Format::Rgba8) : m_context(context), m_format(format) {}

    [[nodiscard]] static std::unique_ptr<GlTexture> create_internal(GlContext& context, int width, int height,
                                                                    std::optional<Rgba8> fill, std::string* error,
                                                                    Format format);
    // Allocates storage of the given size and optionally fills it. Returns the
    // new texture's name, or 0 on failure.
    [[nodiscard]] static unsigned int allocate(GlContext& context, int width, int height,
                                               std::optional<Rgba8> fill, Format format);

    GlContext& m_context;
    Format m_format = Format::Rgba8;
    unsigned int m_id = 0;
    int m_width = 0;
    int m_height = 0;
};

}  // namespace lsp::gl
