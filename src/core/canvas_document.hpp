#pragma once

#include <cstdint>
#include <memory>
#include <optional>

#include "canvas/canvas_backend.hpp"
#include "core/pixel_buffer.hpp"
#include "core/pixel_delta.hpp"
#include "selection/selection_mask.hpp"
#include "selection/selection_ops.hpp"

namespace lsp {

class CanvasDocument {
public:
    CanvasDocument(int width, int height, CanvasBackendKind kind = CanvasBackendKind::Cpu);

    [[nodiscard]] int width() const noexcept { return m_backend->width(); }
    [[nodiscard]] int height() const noexcept { return m_backend->height(); }
    [[nodiscard]] RectI bounds() const noexcept { return {0, 0, width(), height()}; }
    [[nodiscard]] std::uint64_t generation() const noexcept { return m_generation; }

    [[nodiscard]] ICanvasBackend& backend() noexcept { return *m_backend; }
    // Moves the picture to `backend`, which must be as large as the canvas, and
    // keeps painting there. No gesture may be under way.
    void replace_backend(std::unique_ptr<ICanvasBackend> backend);
    [[nodiscard]] SelectionMask& selection() noexcept { return m_selection; }
    [[nodiscard]] const SelectionMask& selection() const noexcept { return m_selection; }
    // Selection contents that have not been written to the canvas yet. Empty
    // between commits.
    [[nodiscard]] std::optional<FloatingContents>& floating() noexcept { return m_floating; }
    [[nodiscard]] const std::optional<FloatingContents>& floating() const noexcept { return m_floating; }
    // The image as it is shown: the canvas, with any floating block drawn over
    // it once flush() has placed the block.
    [[nodiscard]] PixelBuffer flattened() const;
    // The pixels of `region` as they are shown, which is what flattened() holds
    // there, read without the rest of the picture.
    [[nodiscard]] PixelBuffer display_region(RectI region) const;
    // display_region() averaged down by `factor`, or empty when that is no
    // quicker than reading the pixels.
    [[nodiscard]] PixelBuffer display_reduced(RectI region, int factor) const;

    // The canvas pixels as they are now.
    [[nodiscard]] PixelBuffer snapshot() const;
    // Writes `region` of `pixels`, a picture the size of the canvas, to the
    // canvas.
    void write_pixels(const PixelBuffer& pixels, RectI region);
    void undo_delta(const PixelDelta& delta);
    void redo_delta(const PixelDelta& delta);

    void mark_dirty(RectI region);
    std::optional<RectI> flush();

    // A color the floating contents leave out when they are drawn, so what is
    // under them shows through wherever they have it.
    [[nodiscard]] const std::optional<Rgba8>& transparent_color() const noexcept { return m_transparent_color; }
    void set_transparent_color(std::optional<Rgba8> color);

    // Whether the picture is see-through where nothing has been painted, so
    // vacated and newly added space is left clear instead of taking the
    // background color.
    [[nodiscard]] bool transparent_background() const noexcept { return m_transparent_background; }
    void set_transparent_background(bool on) {
        m_transparent_background = on;
        m_backend->set_translucent(on);
    }
    // What space the picture gives up shows: `background`, or nothing at all
    // when the picture is see-through.
    [[nodiscard]] Rgba8 vacated(Rgba8 background) const noexcept {
        return m_transparent_background ? kTransparent : background;
    }

    void restore(PixelBuffer pixels);
    // Exchanges the canvas pixels with `pixels`.
    void swap_pixels(PixelBuffer& pixels);
    void resize(int width, int height, Rgba8 fill);
    void crop_to(RectI region);
    // Stretches the canvas to the new size.
    void scale(int width, int height);
    // Shears the canvas. The room the lean needs is added, and `fill` shows
    // where the lean leaves it uncovered.
    void skew(float horizontal_degrees, float vertical_degrees, Rgba8 fill);

    enum class Rotation { Cw90, Ccw90, R180 };
    void rotate(Rotation rotation);
    void flip_horizontal();
    void flip_vertical();

private:
    // Makes the canvas hold exactly `pixels`, whatever size they are.
    void replace_pixels(const PixelBuffer& pixels);
    // Forgets the picture of the floating block and marks everything dirty.
    void rebuild_flattened();

    std::unique_ptr<ICanvasBackend> m_backend;
    // The canvas with the floating block drawn over it. Empty unless a block is
    // floating, because the canvas is the image the rest of the time.
    PixelBuffer m_with_floating;
    RectI m_dirty;
    SelectionMask m_selection;
    std::optional<FloatingContents> m_floating;
    std::optional<Rgba8> m_transparent_color;
    bool m_transparent_background = false;
    std::uint64_t m_generation = 0;
};

}  // namespace lsp
