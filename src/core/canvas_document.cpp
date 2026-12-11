#include "core/canvas_document.hpp"

#include "core/limits.hpp"
#include "util/diag/telemetry.hpp"

#include <algorithm>
#include <atomic>
#include <utility>

namespace lsp {

namespace {

bool fits_canvas(int width, int height) {
    return width > 0 && height > 0 && width <= kMaxCanvasDimension && height <= kMaxCanvasDimension;
}

}  // namespace


namespace {

std::atomic<std::uint64_t> next_generation{1};

}  // namespace

CanvasDocument::CanvasDocument(std::unique_ptr<ICanvasEngine> engine)
    : m_engine(std::move(engine)),
      m_selection(m_engine->width(), m_engine->height()),
      m_generation(next_generation.fetch_add(1)) {
    mark_dirty(bounds());
}

void CanvasDocument::mark_dirty(RectI region) {
    m_dirty.add(region.intersected(bounds()));
}

void CanvasDocument::set_transparent_color(std::optional<Rgba8> color) {
    if (color == m_transparent_color) return;
    m_transparent_color = color;
    if (m_floating) mark_dirty(bounds());
}

PixelBuffer CanvasDocument::snapshot() const {
    const Scoped timed(*m_telemetry, Step::Snapshot);
    return m_engine->read_region(bounds());
}

PixelBuffer CanvasDocument::flattened() const {
    // A block that has not been flushed yet is not in the picture either.
    return m_floating && m_block_placed ? m_engine->read_display(bounds()) : snapshot();
}

void CanvasDocument::replace_engine(std::unique_ptr<ICanvasEngine> backend) {
    if (!backend || backend->width() != width() || backend->height() != height()) return;
    const PixelBuffer pixels = snapshot();
    backend->write_region(pixels.bounds(), pixels);
    m_engine = std::move(backend);
    m_engine->use_telemetry(*m_telemetry);
    m_engine->set_translucent(m_transparent_background);
    // What is shown, and anything floating over it, is laid out again.
    rebuild_flattened();
}

PixelBuffer CanvasDocument::display_region(RectI region) const {
    region = region.intersected(bounds());
    if (m_floating && m_block_placed) return m_engine->read_display(region);
    return m_engine->read_region(region);
}

PixelBuffer CanvasDocument::display_reduced(RectI region, int factor) const {
    return m_engine->read_reduced(region.intersected(bounds()), factor);
}

PixelBuffer CanvasDocument::read_block(RectI region) const {
    return m_engine->read_region(region.intersected(bounds()));
}

void CanvasDocument::write_block(Point2i origin, const PixelBuffer& block) {
    if (block.width() <= 0 || block.height() <= 0) return;
    m_engine->write_region({origin.x, origin.y, block.width(), block.height()}, block);
}

void CanvasDocument::write_pixels(const PixelBuffer& pixels, RectI region) {
    region = region.intersected(bounds());
    if (region.empty()) return;
    m_engine->write_region(region, pixels.copy_region(region));
}

namespace {

void write_delta_tiles(ICanvasEngine& backend, const PixelDelta& delta, bool before) {
    std::vector<RectI> areas;
    std::vector<PixelBuffer> tiles;
    delta.for_each_tile(before, [&](RectI area, const PixelBuffer& pixels) {
        areas.push_back(area);
        tiles.push_back(pixels);
    });
    backend.write_regions(areas, tiles);
}

}  // namespace

void CanvasDocument::undo_delta(const PixelDelta& delta) {
    if (delta.empty()) return;
    const Scoped timed(*m_telemetry, Step::UndoApply);
    if (!delta.has_bands()) {
        write_delta_tiles(*m_engine, delta, true);
        return;
    }
    PixelBuffer pixels = snapshot();
    delta.undo(pixels);
    write_pixels(pixels, delta.bounds());
}

void CanvasDocument::redo_delta(const PixelDelta& delta) {
    if (delta.empty()) return;
    const Scoped timed(*m_telemetry, Step::UndoApply);
    if (!delta.has_bands()) {
        write_delta_tiles(*m_engine, delta, false);
        return;
    }
    PixelBuffer pixels = snapshot();
    delta.redo(pixels);
    write_pixels(pixels, delta.bounds());
}

std::optional<RectI> CanvasDocument::flush() {
    const std::vector<RectI> regions = flush_regions();
    if (regions.empty()) return std::nullopt;
    RectI combined;
    for (const RectI& region : regions) combined = combined.united(region);
    return combined;
}

std::vector<RectI> CanvasDocument::flush_regions() {
    m_engine->present();
    for (const RectI& written : m_engine->take_dirty_regions()) mark_dirty(written);
    if (m_block_placed != m_floating.has_value()) mark_dirty(bounds());
    if (m_dirty.empty()) return {};
    std::vector<RectI> regions = m_dirty.take();
    // The backend lays the block over the canvas, and only gives the picture
    // back when it is asked for.
    m_block_placed = m_floating.has_value();
    m_engine->set_floating(m_floating ? &*m_floating : nullptr, m_transparent_color);
    return regions;
}

void CanvasDocument::rebuild_flattened() {
    m_generation = next_generation.fetch_add(1);
    m_block_placed = false;
    m_dirty.clear();
    mark_dirty(bounds());
}

bool CanvasDocument::replace_pixels(const PixelBuffer& pixels) {
    if (pixels.width() != width() || pixels.height() != height()) {
        m_engine->resize(pixels.width(), pixels.height(), kTransparent);
        // A backend that cannot hold the size keeps the one it had.
        if (pixels.width() != width() || pixels.height() != height()) return false;
    }
    m_engine->write_region(pixels.bounds(), pixels);
    return true;
}

void CanvasDocument::restore(PixelBuffer pixels) {
    if (!fits_canvas(pixels.width(), pixels.height())) return;
    if (!replace_pixels(pixels)) return;
    rebuild_flattened();
    // Restoring pixels says nothing about the selection: geometry commands
    // hand the mask back themselves, anything else starts deselected.
    m_selection = SelectionMask(width(), height());
    m_floating.reset();
}

bool CanvasDocument::swap_pixels(PixelBuffer& pixels) {
    if (!fits_canvas(pixels.width(), pixels.height())) return false;
    PixelBuffer current = snapshot();
    if (!replace_pixels(pixels)) return false;
    pixels = std::move(current);
    rebuild_flattened();
    return true;
}

void CanvasDocument::resize(int width, int height, Rgba8 fill) {
    if (!fits_canvas(width, height)) return;
    const Scoped timed(*m_telemetry, Step::Resize);
    m_engine->resize(width, height, fill);
    if (this->width() != width || this->height() != height) return;
    rebuild_flattened();
    m_selection = SelectionMask(width, height);
    m_floating.reset();
}

void CanvasDocument::crop_to(RectI region) {
    region = region.intersected(bounds());
    if (region.empty()) return;
    if (m_engine->crop_to(region)) {
        rebuild_flattened();
        m_selection = SelectionMask(width(), height());
        m_floating.reset();
        return;
    }
    restore(snapshot().copy_region(region));
}

void CanvasDocument::scale(int width, int height) {
    if (!fits_canvas(width, height)) return;
    if (m_engine->scale_to(width, height)) {
        rebuild_flattened();
        m_selection = SelectionMask(this->width(), this->height());
        m_floating.reset();
        return;
    }
    restore(snapshot().scaled(width, height));
}

void CanvasDocument::skew(float horizontal_degrees, float vertical_degrees, Rgba8 fill) {
    // A shear past the largest canvas gives an empty picture, which restore()
    // leaves alone.
    restore(snapshot().skewed_horizontal(horizontal_degrees, fill).skewed_vertical(vertical_degrees, fill));
}

void CanvasDocument::rotate(Rotation rotation) {
    const CanvasTransform transform = [&] {
        switch (rotation) {
            case Rotation::Ccw90: return CanvasTransform::RotateCcw90;
            case Rotation::R180: return CanvasTransform::Rotate180;
            case Rotation::Cw90: return CanvasTransform::RotateCw90;
        }
        return CanvasTransform::RotateCw90;
    }();
    if (m_engine->transform_canvas(transform)) {
        rebuild_flattened();
        m_selection = SelectionMask(width(), height());
        m_floating.reset();
        return;
    }
    const PixelBuffer pixels = snapshot();
    switch (rotation) {
        case Rotation::Ccw90: restore(pixels.rotated_90_ccw()); return;
        case Rotation::R180: restore(pixels.rotated_180()); return;
        case Rotation::Cw90: break;
    }
    restore(pixels.rotated_90_cw());
}

void CanvasDocument::flip_horizontal() {
    if (m_engine->transform_canvas(CanvasTransform::FlipHorizontal)) {
        rebuild_flattened();
        m_selection = SelectionMask(width(), height());
        m_floating.reset();
        return;
    }
    restore(snapshot().flipped_horizontal());
}

void CanvasDocument::flip_vertical() {
    if (m_engine->transform_canvas(CanvasTransform::FlipVertical)) {
        rebuild_flattened();
        m_selection = SelectionMask(width(), height());
        m_floating.reset();
        return;
    }
    restore(snapshot().flipped_vertical());
}

}  // namespace lsp
