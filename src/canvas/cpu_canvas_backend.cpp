#include "canvas/cpu_canvas_backend.hpp"

#include <algorithm>
#include <span>
#include <utility>
#include <vector>

#include "config.hpp"
#include "utils/tiles.hpp"

namespace lsp {

CpuCanvasBackend::CpuCanvasBackend(int width, int height, Rgba8 fill) : m_pixels(width, height, fill) {
    mark_dirty(m_pixels.bounds());
}

void CpuCanvasBackend::mark_dirty(RectI region) {
    region = region.intersected(m_pixels.bounds());
    m_dirty = m_dirty.united(region);
    if (!m_recording) return;
    const int columns = ceil_div(m_pixels.width(), kUndoTileSize);
    for_each_tile(region, kUndoTileSize,
                  [&](int column, int row) { m_changed_tiles[grid_index(column, row, columns)] = true; });
}

void CpuCanvasBackend::begin_recording() {
    m_recording = true;
    m_recording_base = m_pixels;
    m_changed_tiles.assign(static_cast<std::size_t>(ceil_div(m_pixels.width(), kUndoTileSize)) *
                               static_cast<std::size_t>(ceil_div(m_pixels.height(), kUndoTileSize)),
                           false);
}

std::vector<TileImage> CpuCanvasBackend::end_recording() {
    std::vector<TileImage> tiles;
    if (!m_recording) return tiles;
    const int columns = ceil_div(m_pixels.width(), kUndoTileSize);
    const int rows = ceil_div(m_pixels.height(), kUndoTileSize);
    for (int row = 0; row < rows; ++row) {
        for (int column = 0; column < columns; ++column) {
            if (!m_changed_tiles[grid_index(column, row, columns)]) continue;
            const RectI area = RectI{column * kUndoTileSize, row * kUndoTileSize, kUndoTileSize, kUndoTileSize}
                                   .intersected(m_pixels.bounds());
            tiles.push_back({area, m_recording_base.copy_region(area)});
        }
    }
    m_recording = false;
    m_recording_base = {};
    m_changed_tiles.clear();
    return tiles;
}

std::vector<PixelBuffer> CpuCanvasBackend::read_regions(std::span<const RectI> regions) const {
    std::vector<PixelBuffer> pictures;
    pictures.reserve(regions.size());
    for (const RectI& region : regions) pictures.push_back(read_region(region));
    return pictures;
}

std::optional<RectI> CpuCanvasBackend::take_dirty_region() {
    if (m_dirty.empty()) return std::nullopt;
    const RectI region = m_dirty;
    m_dirty = {};
    return region;
}

void CpuCanvasBackend::begin_stroke(const BrushParams& params) {
    m_stroke_source = m_pixels;
    m_stroke_area = {};
    m_engine.emplace(params.brush, params.color, clip_or_open(params.clip), &m_stroke_source, params.erase);
}

RectI CpuCanvasBackend::stroke_to(Point2f point) {
    if (!m_engine) return {};
    const RectI area = m_engine->stroke_to(m_pixels, point);
    m_stroke_area = m_stroke_area.united(area);
    mark_dirty(area);
    return area;
}

RectI CpuCanvasBackend::end_stroke() {
    if (!m_engine) return {};
    const RectI area = m_engine->finish(m_pixels);
    mark_dirty(area);
    m_engine.reset();
    m_stroke_source = {};
    m_stroke_area = {};
    return area;
}

void CpuCanvasBackend::cancel_stroke() {
    if (!m_engine) return;
    m_pixels.copy_region_from(m_stroke_source, m_stroke_area);
    mark_dirty(m_stroke_area);
    m_engine.reset();
    m_stroke_source = {};
    m_stroke_area = {};
}

RectI CpuCanvasBackend::stamp(const Dab& dab) {
    const PixelBuffer before = m_pixels;
    BrushEngine engine(dab.params.brush, dab.params.color, clip_or_open(dab.params.clip), &before, dab.params.erase);
    const RectI area = engine.stroke_to(m_pixels, dab.center).united(engine.finish(m_pixels));
    mark_dirty(area);
    return area;
}

RectI CpuCanvasBackend::fill(Point2i seed, Rgba8 color, const SelectionMask* clip) {
    if (!m_pixels.contains(seed.x, seed.y)) return {};
    const SelectionMask& selection = clip_or_open(clip);
    if (!selection.contains(seed.x, seed.y)) return {};

    const Rgba8 target = m_pixels.at(seed.x, seed.y);
    if (target == color) return {};

    const PixelBuffer& readable = m_pixels;
    const auto fillable = [&](int x, int y) { return readable.at(x, y) == target && selection.contains(x, y); };

    RectI dirty;
    std::vector<std::pair<int, int>> seeds{{seed.x, seed.y}};
    while (!seeds.empty()) {
        const auto [seed_x, y] = seeds.back();
        seeds.pop_back();
        if (!fillable(seed_x, y)) continue;

        int left = seed_x;
        int right = seed_x;
        while (left > 0 && fillable(left - 1, y)) --left;
        while (right + 1 < m_pixels.width() && fillable(right + 1, y)) ++right;

        for (int x = left; x <= right; ++x) m_pixels.at(x, y) = color;
        dirty = dirty.united({left, y, right - left + 1, 1});

        for (const int next_y : {y - 1, y + 1}) {
            if (next_y < 0 || next_y >= m_pixels.height()) continue;
            bool in_span = false;
            for (int x = left; x <= right; ++x) {
                const bool match = fillable(x, next_y);
                if (match && !in_span) seeds.emplace_back(x, next_y);
                in_span = match;
            }
        }
    }
    mark_dirty(dirty);
    return dirty;
}

RectI CpuCanvasBackend::clear(RectI region, Rgba8 color) {
    region = region.intersected(m_pixels.bounds());
    for (int y = region.y; y < region.bottom(); ++y) {
        const std::span<Rgba8> row = m_pixels.row(y).subspan(static_cast<std::size_t>(region.x),
                                                             static_cast<std::size_t>(region.width));
        std::ranges::fill(row, color);
    }
    mark_dirty(region);
    return region;
}

PixelBuffer CpuCanvasBackend::read_region(RectI region) const {
    return m_pixels.copy_region(region);
}

void CpuCanvasBackend::write_region(RectI region, const PixelBuffer& source) {
    if (region.empty()) return;
    if (region == m_pixels.bounds() && source.width() == m_pixels.width() && source.height() == m_pixels.height()) {
        m_pixels = source;
    } else {
        m_pixels.blit(region.x, region.y, source);
    }
    mark_dirty(region);
}

void CpuCanvasBackend::set_floating(const FloatingContents* contents, std::optional<Rgba8> transparent) {
    if (contents == nullptr || contents->empty()) {
        m_floating.reset();
    } else {
        m_floating = *contents;
    }
    m_transparent = transparent;
}

PixelBuffer CpuCanvasBackend::read_display(RectI region) const {
    if (!m_floating) return read_region(region);
    PixelBuffer shown = m_pixels;
    draw_floating(shown, *m_floating, region, m_transparent);
    return shown.copy_region(region);
}

void CpuCanvasBackend::resize(int width, int height, Rgba8 fill) {
    if (width == m_pixels.width() && height == m_pixels.height()) return;
    // What was recorded, and a stroke under way, no longer fit the canvas.
    m_recording = false;
    m_recording_base = {};
    m_changed_tiles.clear();
    m_engine.reset();
    m_stroke_source = {};
    m_stroke_area = {};
    PixelBuffer resized(width, height, fill);
    resized.blit(0, 0, m_pixels);
    m_pixels = std::move(resized);
    m_dirty = {};
    mark_dirty(m_pixels.bounds());
}

}  // namespace lsp
