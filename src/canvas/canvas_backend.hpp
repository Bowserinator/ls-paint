#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <span>
#include <vector>

#include "brushes/brush.hpp"
#include "core/pixel_buffer.hpp"
#include "core/types.hpp"
#include "selection/selection_mask.hpp"
#include "selection/selection_ops.hpp"

namespace lsp {

// How a stroke or a dab lays down ink.
struct BrushParams {
    Brush brush;
    Rgba8 color;
    // The selection that holds ink back. It must outlive the stroke. Null means
    // the whole canvas is writable.
    const SelectionMask* clip = nullptr;
    // Takes ink away from the canvas' alpha instead of laying the color on it.
    bool erase = false;
};

// A single mark of the brush.
struct Dab {
    BrushParams params;
    Point2f center;
};

// A handle to the picture a backend can hand to the display directly. A handle
// that is not valid means the picture is only available as pixels.
struct TextureHandle {
    std::uint64_t id = 0;
    int width = 0;
    int height = 0;

    [[nodiscard]] bool valid() const noexcept { return id != 0; }
};

// A square of the canvas and its pixels.
struct TileImage {
    RectI area;
    PixelBuffer pixels;
};

// One flat color laid over rectangles of the canvas.
struct FlatLayer {
    Rgba8 color;
    std::vector<RectI> rects;
};

// A picture in flat colors, made of rectangles. Later layers cover earlier ones.
struct FlatArt {
    std::vector<FlatLayer> layers;
    // Where the one-pixel gaps between the first two layers' colors are closed:
    // a pixel of neither color that has one of them within two pixels on one
    // side and the other within two on the opposite side takes the first color.
    std::optional<RectI> repair;
};

enum class CanvasBackendKind { Cpu, OpenGL };

// The canvas pixels and everything that paints into them. Every operation that
// changes pixels returns the area it changed, and the same area is reported
// by take_dirty_region() until the display has collected it.
class ICanvasBackend {
public:
    virtual ~ICanvasBackend() = default;

    // A stroke is a run of points between begin_stroke() and end_stroke() or
    // cancel_stroke(). Cancelling leaves the canvas as it was before the stroke.
    virtual void begin_stroke(const BrushParams& params) = 0;
    virtual RectI stroke_to(Point2f point) = 0;
    virtual RectI stroke_path(std::span<const Point2f> points) {
        RectI area;
        for (const Point2f& point : points) area = area.united(stroke_to(point));
        return area;
    }
    virtual RectI end_stroke() = 0;
    virtual void cancel_stroke() = 0;

    virtual RectI stamp(const Dab& dab) = 0;
    // Floods the run of pixels that share the seed's color, stopping at the
    // clip's edge.
    virtual RectI fill(Point2i seed, Rgba8 color, const SelectionMask* clip) = 0;
    virtual RectI clear(RectI region, Rgba8 color) = 0;

    // The pixels of `region`, clipped to the canvas.
    [[nodiscard]] virtual PixelBuffer read_region(RectI region) const = 0;
    // The pixels of each of `regions`, clipped to the canvas, in one go.
    [[nodiscard]] virtual std::vector<PixelBuffer> read_regions(std::span<const RectI> regions) const = 0;
    // Puts `source` on the canvas with its top left corner at the region's.
    virtual void write_region(RectI region, const PixelBuffer& source) = 0;
    // Puts each source on the canvas at the matching region.
    virtual void write_regions(std::span<const RectI> regions, std::span<const PixelBuffer> sources) {
        for (std::size_t i = 0; i < regions.size() && i < sources.size(); ++i)
            write_region(regions[i], sources[i]);
    }

    // Keeps the pixels of every square of kUndoTileSize pixels a side that the
    // canvas changes in, as they are before the first change, until
    // end_recording() hands them over. Starting again drops what was kept.
    virtual void begin_recording() = 0;
    [[nodiscard]] virtual std::vector<TileImage> end_recording() = 0;

    // Gives the canvas a new size. What was there stays where it was, and any
    // new area takes `fill`.
    virtual void resize(int width, int height, Rgba8 fill) = 0;
    [[nodiscard]] virtual int width() const = 0;
    [[nodiscard]] virtual int height() const = 0;

    // Shows `contents`, a selection's contents that float above the canvas,
    // without writing them to it. Null takes the block away. Pixels of
    // `transparent`, and fully transparent ones, let the canvas show through.
    // The backend keeps what it needs, so `contents` may change or go away
    // afterwards; the picture only follows it at the next call.
    virtual void set_floating(const FloatingContents* contents, std::optional<Rgba8> transparent) = 0;
    // The pixels of `region` as they are shown: the canvas with the floating
    // contents over it.
    [[nodiscard]] virtual PixelBuffer read_display(RectI region) const = 0;

    // `area` of the shown picture with each block of `factor` by `factor` pixels
    // averaged to one, the colour weighted by its alpha. Empty when the backend
    // has no quicker way to do it than reading the pixels.
    [[nodiscard]] virtual PixelBuffer read_reduced(RectI area, int factor) const = 0;

    // Whether the graphics card does the painting.
    [[nodiscard]] virtual bool uses_graphics_card() const = 0;

    // Paints `art` on the canvas, held back by `clip`, and returns the area it
    // covers. Returns nothing when the backend does not paint art itself, or
    // cannot right now; the canvas is then as it was and the art is left to the
    // caller to paint.
    [[nodiscard]] virtual std::optional<RectI> paint_art(const FlatArt& /*art*/, const SelectionMask* /*clip*/) {
        return std::nullopt;
    }
    // Draws `art`, held back by `clip`, on a transparent picture covering `area`
    // of the canvas, in a texture the display can draw with. Returns false when
    // the backend cannot, and then there is no such texture.
    [[nodiscard]] virtual bool show_art(const FlatArt& /*art*/, RectI /*area*/, const SelectionMask* /*clip*/) {
        return false;
    }
    // The texture of the art last shown. Not valid when there is none.
    [[nodiscard]] virtual TextureHandle art_texture() { return {}; }
    // Lets go of the art shown.
    virtual void hide_art() {}

    // Whether the picture may hold pixels that are not opaque. A texture the
    // display draws is then handed over with each color weighted by its alpha,
    // as the display expects, rather than as it is kept.
    virtual void set_translucent(bool) {}
    // Makes the latest state available to the display.
    virtual void present() = 0;
    // The picture as it is shown, averaged down by 2 to the power of `level`
    // (0 for the picture itself), in a texture the display can draw with.
    // Whoever draws with it sees the picture as it stands now. Not valid when
    // the backend has no such texture.
    [[nodiscard]] virtual TextureHandle display_texture(int level) = 0;

    // The area that changed since the last call.
    [[nodiscard]] virtual std::optional<RectI> take_dirty_region() = 0;
};

// Makes the backend of the requested kind. A kind that cannot be created is
// replaced by the CPU backend and the reason is reported.
[[nodiscard]] std::unique_ptr<ICanvasBackend> create_canvas_backend(CanvasBackendKind kind, int width,
                                                                    int height, Rgba8 fill);

// The kind the environment asks for, defaulting to the CPU.
[[nodiscard]] CanvasBackendKind canvas_backend_kind_from_environment();

// What went wrong the last time the graphics card could not be used, once, for
// the user interface to tell the user. Empty when nothing did.
[[nodiscard]] std::optional<std::string> take_backend_notice();

}  // namespace lsp
