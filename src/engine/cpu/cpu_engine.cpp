#include "engine/cpu/cpu_engine.hpp"

#include "drawing/selection/selection_ops.hpp"

#include <algorithm>
#include <span>
#include <utility>
#include <vector>

#include "core/limits.hpp"
#include "core/raster.hpp"
#include "util/geometry.hpp"

namespace lsp {

CpuEngine::CpuEngine(int width, int height, Rgba8 fill) : m_pixels(width, height, fill) {
    register_cpu_stroke_rasterizer();
    mark_dirty(m_pixels.bounds());
}

void CpuEngine::mark_dirty(RectI region) {
    region = region.intersected(m_pixels.bounds());
    m_dirty.add(region);
    if (!m_recording) return;
    for_each_tile(region, kUndoTileSize, [&](int column, int row) { m_changed_tiles.set(column, row); });
}

void CpuEngine::begin_recording() {
    m_recording = true;
    m_recording_base = m_pixels;
    m_changed_tiles = TileSet(m_pixels.width(), m_pixels.height(), kUndoTileSize);
}

std::vector<TileImage> CpuEngine::end_recording() {
    std::vector<TileImage> tiles;
    if (!m_recording) return tiles;
    m_changed_tiles.for_each_marked([&](int column, int row) {
        const RectI area = m_changed_tiles.area(column, row);
        tiles.push_back({area, m_recording_base.copy_region(area)});
    });
    m_recording = false;
    m_recording_base = {};
    m_changed_tiles = {};
    return tiles;
}

std::vector<PixelBuffer> CpuEngine::read_regions(std::span<const RectI> regions) const {
    std::vector<PixelBuffer> pictures;
    pictures.reserve(regions.size());
    for (const RectI& region : regions) pictures.push_back(read_region(region));
    return pictures;
}

std::optional<RectI> CpuEngine::take_dirty_region() {
    if (m_dirty.empty()) return std::nullopt;
    const RectI region = m_dirty.bounding_box();
    m_dirty.clear();
    return region;
}

std::vector<RectI> CpuEngine::take_dirty_regions() {
    return m_dirty.take();
}

void CpuEngine::begin_stroke(const BrushParams& params) {
    m_stroke_source = m_pixels;
    m_stroke_area = {};
    m_engine.emplace(params.brush, params.color, clip_or_open(params.clip), &m_stroke_source, params.erase);
    m_engine->paint_only_over(params.only_over);
}

RectI CpuEngine::stroke_to(Point2f point) {
    if (!m_engine) return {};
    const RectI area = m_engine->stroke_to(m_pixels, point);
    m_stroke_area = m_stroke_area.united(area);
    mark_dirty(area);
    return area;
}

RectI CpuEngine::end_stroke() {
    if (!m_engine) return {};
    const RectI area = m_engine->finish(m_pixels);
    mark_dirty(area);
    m_engine.reset();
    m_stroke_source = {};
    m_stroke_area = {};
    return area;
}

void CpuEngine::cancel_stroke() {
    if (!m_engine) return;
    m_pixels.copy_region_from(m_stroke_source, m_stroke_area);
    mark_dirty(m_stroke_area);
    m_engine.reset();
    m_stroke_source = {};
    m_stroke_area = {};
}

RectI CpuEngine::stamp(const Dab& dab) {
    const PixelBuffer before = m_pixels;
    BrushEngine engine(dab.params.brush, dab.params.color, clip_or_open(dab.params.clip), &before, dab.params.erase);
    engine.paint_only_over(dab.params.only_over);
    const RectI area = engine.stroke_to(m_pixels, dab.center).united(engine.finish(m_pixels));
    mark_dirty(area);
    return area;
}

RectI CpuEngine::fill(Point2i seed, Rgba8 color, const SelectionMask* clip) {
    const RectI dirty = raster::flood_fill(m_pixels, seed, color, clip_or_open(clip));
    mark_dirty(dirty);
    return dirty;
}

RectI CpuEngine::clear(RectI region, Rgba8 color) {
    region = region.intersected(m_pixels.bounds());
    for (int y = region.y; y < region.bottom(); ++y) {
        const std::span<Rgba8> row = m_pixels.row(y).subspan(static_cast<std::size_t>(region.x),
                                                             static_cast<std::size_t>(region.width));
        std::ranges::fill(row, color);
    }
    mark_dirty(region);
    return region;
}

PixelBuffer CpuEngine::read_region(RectI region) const {
    return m_pixels.copy_region(region);
}

void CpuEngine::write_region(RectI region, const PixelBuffer& source) {
    if (region.empty()) return;
    if (region == m_pixels.bounds() && source.width() == m_pixels.width() && source.height() == m_pixels.height()) {
        m_pixels = source;
    } else {
        m_pixels.blit(region.x, region.y, source);
    }
    mark_dirty(region);
}

void CpuEngine::set_floating(const FloatingContents* contents, std::optional<Rgba8> transparent) {
    if (contents == nullptr || contents->empty()) {
        m_floating.reset();
    } else {
        m_floating = *contents;
    }
    m_transparent = transparent;
}

PixelBuffer CpuEngine::read_display(RectI region) const {
    region = region.intersected(m_pixels.bounds());
    if (!m_floating || region.empty()) return read_region(region);
    PixelBuffer shown = m_pixels.copy_region(region);
    draw_floating(shown, *m_floating, region, m_transparent, {region.x, region.y});
    return shown;
}

void CpuEngine::resize(int width, int height, Rgba8 fill) {
    if (width == m_pixels.width() && height == m_pixels.height()) return;
    // What was recorded, and a stroke under way, no longer fit the canvas.
    m_recording = false;
    m_recording_base = {};
    m_changed_tiles = {};
    m_engine.reset();
    m_stroke_source = {};
    m_stroke_area = {};
    PixelBuffer resized(width, height, fill);
    resized.blit(0, 0, m_pixels);
    m_pixels = std::move(resized);
    m_dirty.clear();
    mark_dirty(m_pixels.bounds());
}

}  // namespace lsp
