#pragma once

#include <memory>
#include <string>

#include "core/pixel_buffer.hpp"
#include "core/types.hpp"
#include "gl/gl_context.hpp"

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
};

class GlTexture {
public:
    // Returns null and sets `error` when the picture cannot be allocated.
    [[nodiscard]] static std::unique_ptr<GlTexture> create(GlContext& context, int width, int height,
                                                           Rgba8 fill, std::string* error = nullptr);
    ~GlTexture();

    GlTexture(const GlTexture&) = delete;
    GlTexture& operator=(const GlTexture&) = delete;

    [[nodiscard]] int width() const noexcept { return m_width; }
    [[nodiscard]] int height() const noexcept { return m_height; }
    [[nodiscard]] RectI bounds() const noexcept { return {0, 0, m_width, m_height}; }
    [[nodiscard]] unsigned int id() const noexcept { return m_id; }

    // Each of these returns false when OpenGL reports a failure.
    bool clear(RectI region, Rgba8 color);
    // Puts `pixels` on the picture with its top left corner at the region's.
    bool upload(RectI region, const PixelBuffer& pixels);
    // Copies `region` of `source` to `destination`. The two must be different
    // pictures.
    bool copy_from(const GlTexture& source, RectI region, Point2i destination);
    // Gives the picture a new size. What was there stays where it was, and any
    // new area takes `fill`. A failure leaves the picture as it was.
    bool resize(int width, int height, Rgba8 fill);

    // The pixels of `region`. Empty when the read fails.
    [[nodiscard]] PixelBuffer read(RectI region) const;

    // Starts reading `region` without waiting for it. Null when the read cannot
    // be started.
    [[nodiscard]] std::unique_ptr<PendingRead> read_async(RectI region) const;

    // Makes the picture what drawing commands write to, with the viewport over
    // all of it, until release_target(). The caller holds the context for
    // that whole time. Returns false when the picture cannot be drawn to.
    [[nodiscard]] bool bind_target();
    void release_target();

private:
    GlTexture(GlContext& context) : m_context(context) {}

    // Allocates storage of the given size and fills it. Returns the new
    // texture's name, or 0 on failure.
    [[nodiscard]] static unsigned int allocate(GlContext& context, int width, int height, Rgba8 fill);

    GlContext& m_context;
    unsigned int m_id = 0;
    int m_width = 0;
    int m_height = 0;
};

}  // namespace lsp::gl
