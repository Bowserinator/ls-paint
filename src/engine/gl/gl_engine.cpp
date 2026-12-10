#include "engine/gl/gl_engine.hpp"

#include "engine/gl/gl_internal.hpp"

namespace lsp {

namespace {

// A picture that is opaque white where `cells` is set and transparent elsewhere.
PixelBuffer mask_picture(const std::vector<std::uint8_t>& cells, int width, int height) {
    PixelBuffer picture(width, height);
    for (int y = 0; y < height; ++y) {
        const std::span<Rgba8> row = picture.row(y);
        for (int x = 0; x < width; ++x)
            row[static_cast<std::size_t>(x)] = cells[grid_index(x, y, width)] != 0 ? kWhite : kTransparent;
    }
    return picture;
}

}  // namespace

std::unique_ptr<GlEngine> GlEngine::create(int width, int height, Rgba8 fill, std::string* error) {
    return create(width, height, fill, gl::GlContext::shared(error), error);
}

std::unique_ptr<GlEngine> GlEngine::create(int width, int height, Rgba8 fill,
                                                         std::shared_ptr<gl::GlContext> context, std::string* error) {
    if (!context) return nullptr;
    std::unique_ptr<GlEngine> backend(new GlEngine(std::move(context)));
    gl::GlContext& gl_context = *backend->m_context;

    backend->m_canvas = gl::GlTexture::create(gl_context, width, height, fill, error);
    if (!backend->m_canvas) return nullptr;

    auto programs = std::make_unique<Programs>();
    const auto build = [&](std::unique_ptr<gl::GlProgram>& program, const char* fragment,
                           const char* vertex = gl_shaders::kVertex) {
        program = gl::GlProgram::create(gl_context, vertex, fragment, error);
        return program != nullptr;
    };
    backend->m_dummy = gl::GlTexture::create(gl_context, 1, 1, kTransparent, error);
    if (!backend->m_dummy) return nullptr;
    if (!build(programs->stamp, gl_shaders::kStamp, gl_shaders::kStampVertex) || !build(programs->reduce, gl_shaders::kReduce) || !build(programs->blur, gl_shaders::kBlurPass) ||
        !build(programs->fill_init, gl_shaders::kFillInit) ||
        !build(programs->fill_scan_start, gl_shaders::kFillScanStart) ||
        !build(programs->fill_scan_step, gl_shaders::kFillScanStep) ||
        !build(programs->fill_merge, gl_shaders::kFillMerge) || !build(programs->fill_diff, gl_shaders::kFillDiff) ||
        !build(programs->fill_extent_blocks, gl_shaders::kFillExtentBlocks) ||
        !build(programs->fill_extent, gl_shaders::kFillExtent) ||
        !build(programs->fill_paint, gl_shaders::kFillPaint) || !build(programs->compose, gl_shaders::kCompose))
        return nullptr;
    const auto try_build = [&](std::unique_ptr<gl::GlProgram>& program, const char* fragment,
                               const char* vertex = gl_shaders::kVertex) {
        std::string reason;
        program = gl::GlProgram::create(gl_context, vertex, fragment, &reason);
        if (!program) LSP_LOG_WARN("the card cannot paint flat art this way: %s", reason.c_str());
    };
    try_build(programs->art_rect, gl_shaders::kArtRect, gl_shaders::kArtVertex);
    try_build(programs->art_repair, gl_shaders::kArtRepair);
    try_build(programs->art_compose, gl_shaders::kArtCompose);
    backend->m_programs = std::move(programs);
    backend->mark_dirty(backend->bounds());
    return backend;
}

GlEngine::GlEngine(std::shared_ptr<gl::GlContext> context) : m_context(std::move(context)) {}

GlEngine::~GlEngine() = default;

void GlEngine::mark_dirty(RectI region) {
    region = region.intersected(bounds());
    m_dirty = m_dirty.united(region);
    m_levels_stale = m_levels_stale.united(region);
    if (m_floating) m_display_stale = m_display_stale.united(region);
}

std::optional<RectI> GlEngine::take_dirty_region() {
    if (m_dirty.empty()) return std::nullopt;
    const RectI region = m_dirty;
    m_dirty = {};
    return region;
}

void GlEngine::record(RectI area) {
    if (!m_recording || area.empty()) return;
    record_regions({&area, 1});
}

void GlEngine::record_regions(std::span<const RectI> areas) {
    if (!m_recording || areas.empty()) return;
    const Scoped timed(*m_telemetry, Step::Undo);
    const RectI canvas_bounds = bounds();
    std::vector<RectI> pending;
    std::vector<std::pair<int, int>> marked;
    for (const RectI& raw : areas) {
        const RectI area = raw.intersected(canvas_bounds);
        if (area.empty()) continue;
        for_each_tile(area, kUndoTileSize, [&](int column, int row) {
            if (!m_recorded_tiles.set(column, row)) return;
            const RectI tile = m_recorded_tiles.area(column, row);
            if (tile.empty()) return;
            pending.push_back(tile);
            marked.emplace_back(column, row);
        });
    }
    if (pending.empty()) return;
    std::unique_ptr<gl::PendingRegionRead> batch = m_canvas->read_regions_async(pending);
    if (!batch) {
        for (const auto& [column, row] : marked) m_recorded_tiles.unset(column, row);
        return;
    }
    m_recorded.push_back(std::move(batch));
}

void GlEngine::begin_recording() {
    m_recording = true;
    m_recorded.clear();
    m_recorded_tiles = TileSet(width(), height(), kUndoTileSize);
}

std::vector<TileImage> GlEngine::end_recording() {
    // One hold of the context for every batch, instead of one per square.
    const gl::GlContext::Scope scope(*m_context);
    std::vector<TileImage> tiles;
    for (const std::unique_ptr<gl::PendingRegionRead>& batch : m_recorded) {
        if (!batch) continue;
        const std::span<const RectI> areas = batch->areas();
        std::vector<PixelBuffer> pixels = batch->take();
        tiles.reserve(tiles.size() + areas.size());
        for (std::size_t i = 0; i < areas.size() && i < pixels.size(); ++i)
            tiles.push_back({areas[i], std::move(pixels[i])});
    }
    m_recorded.clear();
    m_recorded_tiles = {};
    m_recording = false;
    return tiles;
}

std::vector<PixelBuffer> GlEngine::read_regions(std::span<const RectI> regions) const {
    return m_canvas->read_regions(regions);
}

bool GlEngine::ensure_layer(std::unique_ptr<gl::GlTexture>& texture, std::optional<Rgba8> fill) const {
    if (texture && texture->width() == width() && texture->height() == height()) return true;
    const Scoped timed(*m_telemetry, Step::Layers);
    texture = fill ? gl::GlTexture::create(*m_context, width(), height(), *fill)
                   : gl::GlTexture::create_uninitialized(*m_context, width(), height());
    return texture != nullptr;
}

bool GlEngine::load_clip(const SelectionMask* clip) {
    m_clipped = clip != nullptr && clip->active() && !clip->empty();
    if (!m_clipped) return true;
    // The texture already holds this selection when nothing has changed it.
    if (m_clip_texture && m_clip_texture->width() == width() && m_clip_texture->height() == height() &&
        m_clip_revision == clip->revision())
        return true;
    const Scoped timed(*m_telemetry, Step::Clip);
    m_clip_revision = 0;
    if (!ensure_layer(m_clip_texture) || !m_clip_texture->clear(bounds(), kTransparent)) return false;

    const RectI area = clip->bounds().intersected(bounds());
    if (area.empty()) return true;
    PixelBuffer selected = mask_picture(clip->extract_region(area), area.width, area.height);
    if (!m_clip_texture->upload(area, selected)) return false;
    m_clip_revision = clip->revision();
    return true;
}

bool GlEngine::upload_mask(std::unique_ptr<gl::GlTexture>& texture, int width, int height,
                                  const std::vector<std::uint8_t>& cells) {
    texture = gl::GlTexture::create_uninitialized(*m_context, width, height);
    return texture != nullptr && texture->upload({0, 0, width, height}, mask_picture(cells, width, height));
}

RectI GlEngine::clear(RectI region, Rgba8 color) {
    region = region.intersected(bounds());
    record(region);
    if (!m_canvas->clear(region, color)) return {};
    mark_dirty(region);
    return region;
}

PixelBuffer GlEngine::read_region(RectI region) const {
    return m_canvas->read(region.intersected(bounds()));
}

void GlEngine::write_region(RectI region, const PixelBuffer& source) {
    write_regions({&region, 1}, {&source, 1});
}

void GlEngine::write_regions(std::span<const RectI> regions, std::span<const PixelBuffer> sources) {
    const std::size_t count = std::min(regions.size(), sources.size());
    if (count == 0) return;
    std::vector<RectI> placed;
    placed.reserve(count);
    for (std::size_t i = 0; i < count; ++i) {
        if (regions[i].empty()) continue;
        placed.push_back(RectI{regions[i].x, regions[i].y, sources[i].width(), sources[i].height()});
    }
    record_regions(placed);
    if (!m_canvas->upload_regions(regions, sources)) return;
    for (std::size_t i = 0; i < count; ++i) {
        if (!regions[i].empty()) mark_dirty(regions[i]);
    }
}

void GlEngine::resize(int width, int height, Rgba8 fill) {
    if (width == this->width() && height == this->height()) return;
    cancel_stroke();
    // What was recorded no longer fits the canvas.
    m_recording = false;
    m_recorded.clear();
    if (!m_canvas->resize(width, height, fill)) {
        LSP_LOG_WARN("the graphics card cannot hold a %dx%d canvas, keeping %dx%d", width,
                     height, this->width(), this->height());
        return;
    }
    m_source.reset();
    m_clip_texture.reset();
    m_clip_revision = 0;
    m_display.reset();
    m_art.reset();
    m_art_drawn.reset();
    m_levels.clear();
    m_level_whole.clear();
    m_weighted.reset();
    m_weighted_levels.clear();
    m_levels_stale = {};
    m_laid.reset();
    m_scratch.reset();
    m_blur_a.reset();
    m_blur_b.reset();
    m_dirty = {};
    mark_dirty(bounds());
}

}  // namespace lsp
