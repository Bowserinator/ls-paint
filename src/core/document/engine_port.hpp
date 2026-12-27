#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

#include "drawing/brushes/brush.hpp"
#include "core/document/floating.hpp"
#include "core/pixel_buffer.hpp"
#include "drawing/selection/selection_mask.hpp"
#include "util/diag/telemetry.hpp"
#include "util/types.hpp"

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
    // When set, ink lands only on pixels of exactly this color.
    std::optional<Rgba8> only_over = std::nullopt;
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
    std::uintptr_t sync = 0;

    [[nodiscard]] bool valid() const noexcept { return id != 0; }
};

// A square of the canvas and its pixels.
struct TileImage {
    RectI area;
    PixelBuffer pixels;
};

// One flat color laid over rectangles of the canvas.
struct FlatLayer {
    Rgba8 color = kTransparent;
    std::vector<RectI> rects;
};

// A textured fill hatched over rectangles of the canvas.
struct PatternLayer {
    BrushKind kind = BrushKind::Crayon;
    Rgba8 color = kTransparent;
    int thickness = 1;
    std::vector<RectI> rects;
};

// A textured outline stroked along a path.
struct StrokeLayer {
    BrushKind kind = BrushKind::Crayon;
    Rgba8 color = kTransparent;
    int thickness = 1;
    std::vector<Point2f> points;
    bool closed = false;
};

// A picture made of patterned fills, flat layers and textured strokes.
struct ShapeArt {
    std::vector<PatternLayer> patterns;
    std::vector<FlatLayer> layers;
    std::vector<StrokeLayer> strokes;
    std::optional<RectI> repair;
    float opacity = 1.0f;
};

// Where the canvas pixels are kept.
class PixelStorePort {
public:
    virtual ~PixelStorePort() = default;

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

    // Gives the canvas a new size. What was there stays where it was, and any
    // new area takes `fill`.
    virtual void resize(int width, int height, Rgba8 fill) = 0;
    [[nodiscard]] virtual int width() const = 0;
    [[nodiscard]] virtual int height() const = 0;
};

// Everything that puts ink on the canvas. Every operation returns the area it
// changed, and the same area is reported by DisplayPort::take_dirty_region()
// until the display has collected it.
class PaintPort {
public:
    virtual ~PaintPort() = default;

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

    // Paints `art` on the canvas, held back by `clip`, and returns the area it
    // covers. Returns nothing when the engine cannot paint art, in which case
    // the canvas is unchanged.
    [[nodiscard]] virtual std::optional<RectI> paint_art(const ShapeArt& /*art*/, const SelectionMask* /*clip*/) {
        return std::nullopt;
    }
};

// Keeps what the canvas changes, so a change can be undone.
class RecordingPort {
public:
    virtual ~RecordingPort() = default;

    // Keeps the pixels of every square of kUndoTileSize pixels a side that the
    // canvas changes in, as they are before the first change, until
    // end_recording() hands them over. Starting again drops what was kept.
    virtual void begin_recording() = 0;
    [[nodiscard]] virtual std::vector<TileImage> end_recording() = 0;
};

// What is shown of the canvas, and what changed in it.
class DisplayPort {
public:
    virtual ~DisplayPort() = default;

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
    // averaged to one, the color weighted by its alpha. Empty when the engine
    // has no quicker way to do it than reading the pixels.
    [[nodiscard]] virtual PixelBuffer read_reduced(RectI area, int factor) const = 0;

    // Draws `art`, held back by `clip`, on a transparent picture covering `area`
    // of the canvas. Returns false when the engine cannot.
    [[nodiscard]] virtual bool show_art(const ShapeArt& /*art*/, RectI /*area*/, const SelectionMask* /*clip*/) {
        return false;
    }
    // Lets go of the art shown.
    virtual void hide_art() {}

    // Adjusts `selection` and `floating` to preview a resize without resampling when supported.
    [[nodiscard]] virtual bool preview_resize(SelectionMask& /*selection*/, FloatingContents& /*floating*/,
                                              RectI /*bounds*/) {
        return false;
    }

    // Adjusts `selection` and `floating` to preview a turn by `degrees` without resampling when supported.
    [[nodiscard]] virtual bool preview_turn(SelectionMask& /*selection*/, FloatingContents& /*floating*/,
                                            float /*degrees*/) {
        return false;
    }

    // Whether the picture may hold pixels that are not opaque. A texture the
    // display draws is then handed over with each color weighted by its alpha,
    // as the display expects, rather than as it is kept.
    virtual void set_translucent(bool) {}
    // Makes the latest state available to the display.
    virtual void present() = 0;
    // The area that changed since the last call.
    [[nodiscard]] virtual std::optional<RectI> take_dirty_region() = 0;
    [[nodiscard]] virtual std::vector<RectI> take_dirty_regions() {
        if (const std::optional<RectI> region = take_dirty_region(); region && !region->empty())
            return {*region};
        return {};
    }
};

// Pictures an engine can hand to the display directly. Only engines that keep
// them in textures offer this.
class TextureExport {
public:
    virtual ~TextureExport() = default;

    // The picture as it is shown, averaged down by 2 to the power of `level`
    // (0 for the picture itself), in a texture the display can draw with.
    // Whoever draws with it sees the picture as it stands now.
    [[nodiscard]] virtual TextureHandle texture(int level) = 0;
    // The art last shown. Not valid when there is none.
    [[nodiscard]] virtual TextureHandle art_texture() = 0;

    // Asynchronous texture export for a shared OpenGL context.
    [[nodiscard]] virtual TextureHandle texture_async(int level) { return texture(level); }
    [[nodiscard]] virtual TextureHandle art_texture_async() { return art_texture(); }
    virtual void wait_texture_sync(const TextureHandle& /*handle*/) {}
    virtual void release_retired_textures() {}
};

enum class CanvasTransform { RotateCw90, RotateCcw90, Rotate180, FlipHorizontal, FlipVertical };

// What an engine is and how the rest of the program should treat it.
struct EngineInfo {
    std::string_view name;
    // The shortest time between two refreshes that pointer movement asks for.
    int input_coalesce_ms = 0;
    // Whether paint_art() and show_art() do anything.
    bool paints_art = false;
};

// The canvas pixels and everything that paints into them.
class ICanvasEngine : public PixelStorePort, public PaintPort, public RecordingPort, public DisplayPort {
public:
    [[nodiscard]] virtual EngineInfo info() const = 0;
    // Where the engine reports how long its steps take.
    virtual void use_telemetry(Telemetry&) {}
    // Null when the engine has no textures to hand over.
    [[nodiscard]] virtual TextureExport* texture_export() { return nullptr; }

    [[nodiscard]] virtual bool crop_to(RectI /*region*/) { return false; }
    [[nodiscard]] virtual bool scale_to(int /*width*/, int /*height*/) { return false; }
    [[nodiscard]] virtual bool transform_canvas(CanvasTransform /*transform*/) { return false; }
};

}  // namespace lsp
