#include "core/canvas_document.hpp"

#include <algorithm>
#include <atomic>
#include <utility>

namespace lsp {

namespace {

std::atomic<std::uint64_t> next_generation{1};

}  // namespace

CanvasDocument::CanvasDocument(int width, int height, CanvasBackendKind kind)
    : m_backend(create_canvas_backend(kind, width, height, kWhite)),
      m_selection(width, height),
      m_generation(next_generation.fetch_add(1)) {
    mark_dirty(bounds());
}

void CanvasDocument::mark_dirty(RectI region) {
    m_dirty = m_dirty.united(region.intersected(bounds()));
}

void CanvasDocument::set_transparent_color(std::optional<Rgba8> color) {
    if (color == m_transparent_color) return;
    m_transparent_color = color;
    if (m_floating) mark_dirty(bounds());
}

PixelBuffer CanvasDocument::snapshot() const {
    return m_backend->read_region(bounds());
}

PixelBuffer CanvasDocument::flattened() const {
    // A block that has not been flushed yet is not in the picture either.
    return m_floating && m_with_floating.width() > 0 ? m_with_floating : snapshot();
}

void CanvasDocument::replace_backend(std::unique_ptr<ICanvasBackend> backend) {
    if (!backend || backend->width() != width() || backend->height() != height()) return;
    const PixelBuffer pixels = snapshot();
    backend->write_region(pixels.bounds(), pixels);
    m_backend = std::move(backend);
    m_backend->set_translucent(m_transparent_background);
    // What is shown, and anything floating over it, is laid out again.
    rebuild_flattened();
}

PixelBuffer CanvasDocument::display_region(RectI region) const {
    region = region.intersected(bounds());
    if (m_floating && m_with_floating.width() > 0) return m_with_floating.copy_region(region);
    return m_backend->read_region(region);
}

PixelBuffer CanvasDocument::display_reduced(RectI region, int factor) const {
    if (m_floating && m_with_floating.width() > 0) return {};
    return m_backend->read_reduced(region.intersected(bounds()), factor);
}

void CanvasDocument::write_pixels(const PixelBuffer& pixels, RectI region) {
    region = region.intersected(bounds());
    if (region.empty()) return;
    m_backend->write_region(region, pixels.copy_region(region));
}

void CanvasDocument::undo_delta(const PixelDelta& delta) {
    if (delta.empty()) return;
    if (!delta.has_bands()) {
        delta.for_each_tile(true, [&](RectI area, const PixelBuffer& pixels) { m_backend->write_region(area, pixels); });
        return;
    }
    PixelBuffer pixels = snapshot();
    delta.undo(pixels);
    write_pixels(pixels, delta.bounds());
}

void CanvasDocument::redo_delta(const PixelDelta& delta) {
    if (delta.empty()) return;
    if (!delta.has_bands()) {
        delta.for_each_tile(false, [&](RectI area, const PixelBuffer& pixels) { m_backend->write_region(area, pixels); });
        return;
    }
    PixelBuffer pixels = snapshot();
    delta.redo(pixels);
    write_pixels(pixels, delta.bounds());
}

std::optional<RectI> CanvasDocument::flush() {
    m_backend->present();
    if (const std::optional<RectI> written = m_backend->take_dirty_region()) mark_dirty(*written);
    if (m_dirty.empty()) return std::nullopt;
    const RectI region = m_dirty;
    m_dirty = {};
    if (!m_floating) {
        m_backend->set_floating(nullptr, std::nullopt);
        m_with_floating = {};
        return region;
    }
    // Only the part that changed is read again from the backend, which lays the
    // block over the canvas.
    m_backend->set_floating(&*m_floating, m_transparent_color);
    if (m_with_floating.width() == 0) {
        m_with_floating = m_backend->read_display(bounds());
    } else {
        m_with_floating.blit(region.x, region.y, m_backend->read_display(region));
    }
    return region;
}

void CanvasDocument::rebuild_flattened() {
    m_generation = next_generation.fetch_add(1);
    m_with_floating = {};
    m_dirty = {};
    mark_dirty(bounds());
}

void CanvasDocument::replace_pixels(const PixelBuffer& pixels) {
    if (pixels.width() != width() || pixels.height() != height())
        m_backend->resize(pixels.width(), pixels.height(), kTransparent);
    m_backend->write_region(pixels.bounds(), pixels);
}

void CanvasDocument::restore(PixelBuffer pixels) {
    if (pixels.width() <= 0 || pixels.height() <= 0) return;
    replace_pixels(pixels);
    rebuild_flattened();
    // Restoring pixels says nothing about the selection: geometry commands
    // hand the mask back themselves, anything else starts deselected.
    m_selection = SelectionMask(width(), height());
    m_floating.reset();
}

void CanvasDocument::swap_pixels(PixelBuffer& pixels) {
    if (pixels.width() <= 0 || pixels.height() <= 0) return;
    PixelBuffer current = snapshot();
    replace_pixels(pixels);
    pixels = std::move(current);
    rebuild_flattened();
}

void CanvasDocument::resize(int width, int height, Rgba8 fill) {
    m_backend->resize(width, height, fill);
    rebuild_flattened();
    m_selection = SelectionMask(width, height);
    m_floating.reset();
}

void CanvasDocument::crop_to(RectI region) {
    region = region.intersected(bounds());
    if (region.empty()) return;
    restore(snapshot().copy_region(region));
}

void CanvasDocument::scale(int width, int height) {
    restore(snapshot().scaled(width, height));
}

void CanvasDocument::skew(float horizontal_degrees, float vertical_degrees, Rgba8 fill) {
    restore(snapshot().skewed_horizontal(horizontal_degrees, fill).skewed_vertical(vertical_degrees, fill));
}

void CanvasDocument::rotate(Rotation rotation) {
    const PixelBuffer pixels = snapshot();
    switch (rotation) {
        case Rotation::Ccw90: restore(pixels.rotated_90_ccw()); return;
        case Rotation::R180: restore(pixels.rotated_180()); return;
        case Rotation::Cw90: break;
    }
    restore(pixels.rotated_90_cw());
}

void CanvasDocument::flip_horizontal() {
    restore(snapshot().flipped_horizontal());
}

void CanvasDocument::flip_vertical() {
    restore(snapshot().flipped_vertical());
}

}  // namespace lsp
