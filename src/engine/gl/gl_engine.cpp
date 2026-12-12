#include "engine/gl/gl_engine.hpp"

#include "engine/gl/gl_internal.hpp"

namespace lsp {

namespace {

constexpr std::size_t kMaxPoolBytes = 64u * kBytesPerMiB;
constexpr std::size_t kMaxPoolTextures = 64;

std::size_t texture_bytes(int width, int height, gl::GlTexture::Format format) noexcept {
    if (width <= 0 || height <= 0) return 0;
    const std::size_t bpp = format == gl::GlTexture::Format::R8 ? 1u : 4u;
    return static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * bpp;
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
    if (!build(programs->stamp, gl_shaders::kStamp, gl_shaders::kStampVertex) ||
        !build(programs->reduce, gl_shaders::kReduce) || !build(programs->blur, gl_shaders::kBlurPass) ||
        !build(programs->fill_init, gl_shaders::kFillInit) ||
        !build(programs->fill_scan_start, gl_shaders::kFillScanStart) ||
        !build(programs->fill_scan_step, gl_shaders::kFillScanStep) ||
        !build(programs->fill_merge, gl_shaders::kFillMerge) || !build(programs->fill_diff, gl_shaders::kFillDiff) ||
        !build(programs->fill_extent_blocks, gl_shaders::kFillExtentBlocks) ||
        !build(programs->fill_extent, gl_shaders::kFillExtent) ||
        !build(programs->fill_paint, gl_shaders::kFillPaint) || !build(programs->compose, gl_shaders::kCompose) ||
        !build(programs->transform, gl_shaders::kTransform))
        return nullptr;
    const auto try_build = [&](std::unique_ptr<gl::GlProgram>& program, const char* fragment,
                               const char* vertex = gl_shaders::kVertex) {
        std::string reason;
        program = gl::GlProgram::create(gl_context, vertex, fragment, &reason);
        if (!program) LSP_LOG_WARN("the card cannot paint flat art this way: %s", reason.c_str());
    };
    try_build(programs->art_rect, gl_shaders::kArtRect, gl_shaders::kArtVertex);
    try_build(programs->art_pattern, gl_shaders::kArtPattern);
    try_build(programs->art_repair, gl_shaders::kArtRepair);
    try_build(programs->art_compose, gl_shaders::kArtCompose);
    try_build(programs->art_blend, gl_shaders::kArtBlend);
    backend->m_programs = std::move(programs);
    backend->mark_dirty(backend->bounds());
    return backend;
}

GlEngine::GlEngine(std::shared_ptr<gl::GlContext> context) : m_context(std::move(context)) {}

GlEngine::~GlEngine() = default;

void GlEngine::mark_levels_stale(RectI region) {
    region = region.intersected(bounds());
    if (region.empty()) return;
    for (DirtyRegions& stale : m_level_stale) stale.add(region);
    if (m_translucent) {
        m_weighted_stale.add(region);
        for (DirtyRegions& stale : m_weighted_levels_stale) stale.add(region);
    }
}

void GlEngine::mark_dirty(RectI region) {
    region = region.intersected(bounds());
    if (region.empty()) return;
    m_dirty.add(region);
    mark_levels_stale(region);
    if (m_floating) m_display_stale.add(region);
}

std::optional<RectI> GlEngine::take_dirty_region() {
    if (m_dirty.empty()) return std::nullopt;
    const RectI region = m_dirty.bounding_box();
    m_dirty.clear();
    return region;
}

std::vector<RectI> GlEngine::take_dirty_regions() { return m_dirty.take(); }

std::unique_ptr<gl::GlTexture> GlEngine::acquire_texture(int width, int height, bool exact,
                                                         gl::GlTexture::Format format) const {
    if (width <= 0 || height <= 0) return nullptr;
    const std::size_t wanted = texture_bytes(width, height, format);
    std::optional<std::size_t> best;
    std::size_t best_bytes = 0;
    for (std::size_t i = 0; i < m_texture_pool.size(); ++i) {
        const gl::GlTexture* entry = m_texture_pool[i].get();
        if (entry == nullptr || entry->format() != format) continue;
        if (exact) {
            if (entry->width() == width && entry->height() == height) {
                best = i;
                break;
            }
            continue;
        }
        if (entry->width() < width || entry->height() < height) continue;
        const std::size_t bytes = texture_bytes(entry->width(), entry->height(), format);
        if (bytes > wanted * 4u) continue;
        if (!best || bytes < best_bytes) {
            best = i;
            best_bytes = bytes;
        }
    }
    if (best) {
        std::unique_ptr<gl::GlTexture> reused = std::move(m_texture_pool[*best]);
        m_texture_pool.erase(m_texture_pool.begin() + static_cast<std::ptrdiff_t>(*best));
        m_pool_bytes -= texture_bytes(reused->width(), reused->height(), reused->format());
        return reused;
    }
    return gl::GlTexture::create_uninitialized(*m_context, width, height, nullptr, format);
}

std::unique_ptr<gl::GlTexture> GlEngine::acquire_cleared_texture(int width, int height, Rgba8 fill, bool exact,
                                                                 gl::GlTexture::Format format) const {
    if (width <= 0 || height <= 0) return nullptr;
    std::unique_ptr<gl::GlTexture> texture = acquire_texture(width, height, exact, format);
    if (texture && texture->clear({0, 0, width, height}, fill)) return texture;
    return gl::GlTexture::create(*m_context, width, height, fill, nullptr, format);
}

void GlEngine::release_texture(std::unique_ptr<gl::GlTexture>& texture) const {
    if (!texture) return;
    std::unique_ptr<gl::GlTexture> held = std::move(texture);
    const std::size_t bytes = texture_bytes(held->width(), held->height(), held->format());
    if (bytes == 0 || bytes > kMaxPoolBytes) return;
    while (!m_texture_pool.empty() &&
           (m_texture_pool.size() >= kMaxPoolTextures || m_pool_bytes + bytes > kMaxPoolBytes)) {
        const gl::GlTexture* front = m_texture_pool.front().get();
        m_pool_bytes -= texture_bytes(front->width(), front->height(), front->format());
        m_texture_pool.erase(m_texture_pool.begin());
    }
    m_pool_bytes += bytes;
    m_texture_pool.push_back(std::move(held));
}

void GlEngine::clear_texture_pool() const {
    m_texture_pool.clear();
    m_pool_bytes = 0;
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
    const RectI area = clip->bounds().intersected(bounds());
    if (m_clip_revision == clip->revision() && (area.empty() || (m_clip_texture && m_clip_area == area)))
        return true;
    const Scoped timed(*m_telemetry, Step::Clip);
    m_clip_revision = 0;
    m_clip_area = area;
    if (area.empty()) {
        release_texture(m_clip_texture);
        m_clip_revision = clip->revision();
        return true;
    }
    if (!m_clip_texture || m_clip_texture->format() != gl::GlTexture::Format::R8 ||
        m_clip_texture->width() != area.width || m_clip_texture->height() != area.height) {
        release_texture(m_clip_texture);
        m_clip_texture = acquire_texture(area.width, area.height, true, gl::GlTexture::Format::R8);
        if (!m_clip_texture) return false;
    }
    const std::vector<std::uint8_t> selected = clip->extract_region(area);
    if (!m_clip_texture->upload_r8({0, 0, area.width, area.height}, selected, area.width)) return false;
    m_clip_revision = clip->revision();
    return true;
}

bool GlEngine::upload_mask(std::unique_ptr<gl::GlTexture>& texture, int width, int height,
                           const std::vector<std::uint8_t>& cells) {
    if (!texture || texture->format() != gl::GlTexture::Format::R8 || texture->width() != width ||
        texture->height() != height) {
        release_texture(texture);
        texture = acquire_texture(width, height, true, gl::GlTexture::Format::R8);
    }
    return texture != nullptr && texture->upload_r8({0, 0, width, height}, cells, width);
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

void GlEngine::reset_after_geometry() {
    release_texture(m_clip_texture);
    m_clip_revision = 0;
    m_clip_area = {};
    m_floating = false;
    m_floating_state = {};
    release_texture(m_floating_content);
    release_texture(m_floating_mask);
    release_texture(m_floating_origin);
    m_display.reset();
    m_display_stale.clear();
    release_texture(m_reduced);
    release_texture(m_art);
    release_texture(m_art_drawn);
    m_levels.clear();
    m_level_stale.clear();
    m_weighted.reset();
    m_weighted_stale.clear();
    m_weighted_levels.clear();
    m_weighted_levels_stale.clear();
    reset_stroke_resources();
    clear_texture_pool();
    m_dirty.clear();
    mark_dirty(bounds());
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
    reset_after_geometry();
}

bool GlEngine::crop_to(RectI region) {
    region = region.intersected(bounds());
    if (region.empty()) return false;
    if (region == bounds()) {
        reset_after_geometry();
        return true;
    }
    cancel_stroke();
    m_recording = false;
    m_recorded.clear();
    const gl::GlContext::Scope scope(*m_context);
    if (!scope.ok()) return false;
    std::unique_ptr<gl::GlTexture> next = gl::GlTexture::create_uninitialized(*m_context, region.width, region.height);
    if (!next || !next->copy_from(*m_canvas, region, {0, 0})) return false;
    m_canvas = std::move(next);
    reset_after_geometry();
    return true;
}

bool GlEngine::apply_gpu_transform(int width, int height, int mode) {
    if (width <= 0 || height <= 0 || !m_programs || !m_programs->transform) return false;
    cancel_stroke();
    m_recording = false;
    m_recorded.clear();
    const gl::GlContext::Scope scope(*m_context);
    if (!scope.ok()) return false;
    std::unique_ptr<gl::GlTexture> next = gl::GlTexture::create_uninitialized(*m_context, width, height);
    if (!next) return false;
    {
        Pass pass(*m_context, *m_programs->transform, *next);
        if (!pass.ok()) return false;
        pass.texture("u_source", 0, *m_canvas);
        pass.i2("u_source_size", m_canvas->width(), m_canvas->height());
        pass.i1("u_mode", mode);
        pass.draw({0, 0, width, height});
    }
    if (m_context->take_error()) return false;
    m_canvas = std::move(next);
    reset_after_geometry();
    return true;
}

bool GlEngine::scale_to(int width, int height) {
    return apply_gpu_transform(width, height, 5);
}

bool GlEngine::transform_canvas(CanvasTransform transform) {
    const int w = width();
    const int h = height();
    switch (transform) {
        case CanvasTransform::RotateCw90: return apply_gpu_transform(h, w, 0);
        case CanvasTransform::RotateCcw90: return apply_gpu_transform(h, w, 1);
        case CanvasTransform::Rotate180: return apply_gpu_transform(w, h, 2);
        case CanvasTransform::FlipHorizontal: return apply_gpu_transform(w, h, 3);
        case CanvasTransform::FlipVertical: return apply_gpu_transform(w, h, 4);
    }
    return false;
}

}  // namespace lsp
