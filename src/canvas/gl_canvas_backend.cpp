#include "canvas/gl_canvas_backend.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <span>
#include <utility>

#include "canvas/cpu_canvas_backend.hpp"
#include "canvas/gl_canvas_shaders.hpp"
#include "config.hpp"
#include "utils/math.hpp"
#include "utils/tiles.hpp"
#include "utils/timing.hpp"

namespace lsp {

namespace {

// The widest tip whose edge the card places on exactly the pixels the
// processor does.
constexpr int kMaxHardTipSize = 2048;
// Pixels a side of the squares of the stroke's source that a tip picking up
// colour reads at a time.
constexpr int kPickupTileSize = 64;
// The most rounds of spreading a flood is given before the card gives up.
constexpr int kMaxFloodRounds = 1 << 20;

gl::Float unit_of(std::uint8_t channel) {
    return static_cast<gl::Float>(channel) / kChannelMaxFloat;
}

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

std::uint64_t tile_key(int column, int row) {
    return (static_cast<std::uint64_t>(static_cast<std::uint32_t>(row)) << 32) |
           static_cast<std::uint32_t>(column);
}

}  // namespace

struct GlCanvasBackend::Programs {
    std::unique_ptr<gl::GlProgram> stamp;
    std::unique_ptr<gl::GlProgram> blur;
    std::unique_ptr<gl::GlProgram> fill_init;
    std::unique_ptr<gl::GlProgram> fill_scan_start;
    std::unique_ptr<gl::GlProgram> fill_scan_step;
    std::unique_ptr<gl::GlProgram> fill_merge;
    std::unique_ptr<gl::GlProgram> fill_diff;
    std::unique_ptr<gl::GlProgram> fill_extent_blocks;
    std::unique_ptr<gl::GlProgram> fill_extent;
    std::unique_ptr<gl::GlProgram> fill_paint;
    std::unique_ptr<gl::GlProgram> compose;
    std::unique_ptr<gl::GlProgram> reduce;
    // These only serve art, which the processor can paint too, so a card that
    // refuses them still paints everything else.
    std::unique_ptr<gl::GlProgram> art_rect;
    std::unique_ptr<gl::GlProgram> art_repair;
    std::unique_ptr<gl::GlProgram> art_compose;
};

// One program drawing rectangles into one picture. The context is held and the
// picture is the target for as long as the pass lives.
class GlCanvasBackend::Pass {
public:
    Pass(gl::GlContext& context, const gl::GlProgram& program, gl::GlTexture& target)
        : m_scope(context), m_context(context), m_program(program), m_target(target) {
        if (!m_scope.ok() || !m_target.bind_target()) return;
        m_ok = true;
        m_program.use();
        i2("u_target", target.width(), target.height());
    }

    ~Pass() {
        if (!m_ok) return;
        const gl::Api& api = m_context.api();
        api.BindVertexArray(0);
        for (unsigned unit = 0; unit < m_units; ++unit) {
            api.ActiveTexture(gl::kTexture0 + unit);
            api.BindTexture(gl::kTexture2D, 0);
        }
        api.ActiveTexture(gl::kTexture0);
        m_target.release_target();
        (void)m_context.take_error();
    }

    Pass(const Pass&) = delete;
    Pass& operator=(const Pass&) = delete;

    [[nodiscard]] bool ok() const noexcept { return m_ok; }

    void i1(const char* name, int value) const { api().Uniform1i(m_program.uniform(name), value); }
    void i2(const char* name, int x, int y) const { api().Uniform2i(m_program.uniform(name), x, y); }
    void i4(const char* name, int x, int y, int z, int w) const {
        api().Uniform4i(m_program.uniform(name), x, y, z, w);
    }
    void f1(const char* name, float value) const { api().Uniform1f(m_program.uniform(name), value); }
    void f2(const char* name, float x, float y) const { api().Uniform2f(m_program.uniform(name), x, y); }
    void f4(const char* name, float x, float y, float z, float w) const {
        api().Uniform4f(m_program.uniform(name), x, y, z, w);
    }

    // Makes `texture` what the sampler `name` reads, from texture unit `unit`.
    void texture(const char* name, unsigned unit, const gl::GlTexture& texture) {
        api().ActiveTexture(gl::kTexture0 + unit);
        api().BindTexture(gl::kTexture2D, texture.id());
        i1(name, static_cast<int>(unit));
        m_units = std::max(m_units, unit + 1);
    }

    void draw(RectI rect) const {
        if (!m_ok || rect.empty()) return;
        i4("u_rect", rect.x, rect.y, rect.width, rect.height);
        api().BindVertexArray(m_context.vertex_array());
        api().DrawArrays(gl::kTriangleStrip, 0, 4);
    }

    void draw_instances(int count) const {
        if (!m_ok || count <= 0) return;
        api().BindVertexArray(m_context.vertex_array());
        api().DrawArraysInstanced(gl::kTriangleStrip, 0, 4, count);
    }

private:
    [[nodiscard]] const gl::Api& api() const { return m_context.api(); }

    gl::GlContext::Scope m_scope;
    gl::GlContext& m_context;
    const gl::GlProgram& m_program;
    gl::GlTexture& m_target;
    unsigned m_units = 0;
    bool m_ok = false;
};

// The stroke's source as a tip that picks up colour sees it. Squares of it are
// read from the card the first time they are looked at.
class GlCanvasBackend::SourceView final : public PickupSource {
public:
    explicit SourceView(GlCanvasBackend& owner) : m_owner(owner) {}

    [[nodiscard]] bool contains(int x, int y) const override { return m_owner.bounds().contains(x, y); }
    [[nodiscard]] Rgba8 at(int x, int y) const override { return m_owner.source_pixel(x, y); }

private:
    GlCanvasBackend& m_owner;
};

std::unique_ptr<GlCanvasBackend> GlCanvasBackend::create(int width, int height, Rgba8 fill, std::string* error) {
    return create(width, height, fill, gl::GlContext::shared(error), error);
}

std::unique_ptr<GlCanvasBackend> GlCanvasBackend::create(int width, int height, Rgba8 fill,
                                                         std::shared_ptr<gl::GlContext> context, std::string* error) {
    if (!context) return nullptr;
    std::unique_ptr<GlCanvasBackend> backend(new GlCanvasBackend(std::move(context)));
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
        if (!program) std::fprintf(stderr, "ls_paint: the card cannot paint flat art this way: %s\n", reason.c_str());
    };
    try_build(programs->art_rect, gl_shaders::kArtRect, gl_shaders::kArtVertex);
    try_build(programs->art_repair, gl_shaders::kArtRepair);
    try_build(programs->art_compose, gl_shaders::kArtCompose);
    backend->m_programs = std::move(programs);
    backend->mark_dirty(backend->bounds());
    return backend;
}

GlCanvasBackend::GlCanvasBackend(std::shared_ptr<gl::GlContext> context) : m_context(std::move(context)) {}

GlCanvasBackend::~GlCanvasBackend() = default;

void GlCanvasBackend::mark_dirty(RectI region) {
    region = region.intersected(bounds());
    m_dirty = m_dirty.united(region);
    m_levels_stale = m_levels_stale.united(region);
    if (m_floating) m_display_stale = m_display_stale.united(region);
}

std::optional<RectI> GlCanvasBackend::take_dirty_region() {
    if (m_dirty.empty()) return std::nullopt;
    const RectI region = m_dirty;
    m_dirty = {};
    return region;
}

void GlCanvasBackend::record(RectI area) {
    if (!m_recording || area.empty()) return;
    record_regions({&area, 1});
}

void GlCanvasBackend::record_regions(std::span<const RectI> areas) {
    if (!m_recording || areas.empty()) return;
    const timing::Scoped timed(timing::Undo);
    const int columns = ceil_div(width(), kUndoTileSize);
    const RectI canvas_bounds = bounds();
    std::vector<RectI> pending;
    std::vector<std::size_t> indices;
    for (const RectI& raw : areas) {
        const RectI area = raw.intersected(canvas_bounds);
        if (area.empty()) continue;
        for_each_tile(area, kUndoTileSize, [&](int column, int row) {
            const std::size_t index = grid_index(column, row, columns);
            if (m_recorded_tiles[index]) return;
            m_recorded_tiles[index] = true;
            const RectI tile =
                RectI{column * kUndoTileSize, row * kUndoTileSize, kUndoTileSize, kUndoTileSize}.intersected(canvas_bounds);
            if (tile.empty()) return;
            pending.push_back(tile);
            indices.push_back(index);
        });
    }
    if (pending.empty()) return;
    std::unique_ptr<gl::PendingRegionRead> batch = m_canvas->read_regions_async(pending);
    if (!batch) {
        for (const std::size_t index : indices) m_recorded_tiles[index] = false;
        return;
    }
    m_recorded.push_back(std::move(batch));
}

void GlCanvasBackend::begin_recording() {
    m_recording = true;
    m_recorded.clear();
    m_recorded_tiles.assign(static_cast<std::size_t>(ceil_div(width(), kUndoTileSize)) *
                                static_cast<std::size_t>(ceil_div(height(), kUndoTileSize)),
                            false);
}

std::vector<TileImage> GlCanvasBackend::end_recording() {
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
    m_recorded_tiles.clear();
    m_recording = false;
    return tiles;
}

std::vector<PixelBuffer> GlCanvasBackend::read_regions(std::span<const RectI> regions) const {
    return m_canvas->read_regions(regions);
}

bool GlCanvasBackend::ensure_layer(std::unique_ptr<gl::GlTexture>& texture, std::optional<Rgba8> fill) const {
    if (texture && texture->width() == width() && texture->height() == height()) return true;
    const timing::Scoped timed(timing::Layers);
    texture = fill ? gl::GlTexture::create(*m_context, width(), height(), *fill)
                   : gl::GlTexture::create_uninitialized(*m_context, width(), height());
    return texture != nullptr;
}

bool GlCanvasBackend::load_clip(const SelectionMask* clip) {
    m_clipped = clip != nullptr && clip->active() && !clip->empty();
    if (!m_clipped) return true;
    // The texture already holds this selection when nothing has changed it.
    if (m_clip_texture && m_clip_texture->width() == width() && m_clip_texture->height() == height() &&
        m_clip_revision == clip->revision())
        return true;
    const timing::Scoped timed(timing::Clip);
    m_clip_revision = 0;
    if (!ensure_layer(m_clip_texture) || !m_clip_texture->clear(bounds(), kTransparent)) return false;

    const RectI area = clip->bounds().intersected(bounds());
    if (area.empty()) return true;
    PixelBuffer selected = mask_picture(clip->extract_region(area), area.width, area.height);
    if (!m_clip_texture->upload(area, selected)) return false;
    m_clip_revision = clip->revision();
    return true;
}

void GlCanvasBackend::reset_stroke_resources() {
    m_stroking = false;
    m_planner.reset();
    m_blurred.reset();
    m_blurred_done.clear();
    m_pickup_tiles.clear();
}

void GlCanvasBackend::capture(RectI area) {
    area = area.intersected(bounds());
    if (area.empty() || m_captured.empty() || !m_source) return;
    const timing::Scoped timed(timing::Capture);
    for_each_tile(area, kUndoTileSize, [&](int column, int row) {
        const std::size_t index = grid_index(column, row, m_captured_columns);
        if (m_captured[index]) return;
        m_captured[index] = true;
        const RectI tile =
            RectI{column * kUndoTileSize, row * kUndoTileSize, kUndoTileSize, kUndoTileSize}.intersected(bounds());
        (void)m_source->copy_from(*m_canvas, tile, {tile.x, tile.y});
    });
}

Rgba8 GlCanvasBackend::source_pixel(int x, int y) {
    const int column = x / kPickupTileSize;
    const int row = y / kPickupTileSize;
    const RectI area = RectI{column * kPickupTileSize, row * kPickupTileSize, kPickupTileSize, kPickupTileSize}
                           .intersected(bounds());
    auto found = m_pickup_tiles.find(tile_key(column, row));
    if (found == m_pickup_tiles.end()) {
        capture(area);
        found = m_pickup_tiles.emplace(tile_key(column, row), m_source->read(area)).first;
    }
    const PixelBuffer& tile = found->second;
    if (!tile.contains(x - area.x, y - area.y)) return kTransparent;
    return tile.at(x - area.x, y - area.y);
}

bool GlCanvasBackend::ensure_scratch(gl::GlTexture& source, RectI area) {
    if (!m_scratch || m_scratch->width() < area.width || m_scratch->height() < area.height) {
        const int wide = std::max(area.width, m_scratch ? m_scratch->width() : 0);
        const int high = std::max(area.height, m_scratch ? m_scratch->height() : 0);
        m_scratch = gl::GlTexture::create_uninitialized(*m_context, wide, high);
        if (!m_scratch) return false;
    }
    return m_scratch->copy_from(source, area, {0, 0});
}

void GlCanvasBackend::begin_stroke(const BrushParams& params) {
    cancel_stroke();
    m_params = params;
    m_stroke_area = {};
    if (!load_clip(params.clip)) return;
    m_planner.emplace(params.brush, params.color);
    m_stroke_described = false;
    const BrushProfile& profile = m_planner->profile();
    const bool needs_source = !m_recording || params.brush.kind == BrushKind::Blur || profile.pickup > 0.0f;
    if (needs_source) {
        if (!ensure_layer(m_source)) {
            m_planner.reset();
            return;
        }
        m_captured_columns = ceil_div(width(), kUndoTileSize);
        m_captured.assign(static_cast<std::size_t>(m_captured_columns) * ceil_div(height(), kUndoTileSize), false);
    } else {
        m_captured_columns = 0;
        m_captured.clear();
    }
    if (profile.flat && !ensure_layer(m_laid, kTransparent)) {
        m_planner.reset();
        return;
    }
    // A tip whose stamps put the colour on whole needs nothing of what is under it.
    m_reads = params.erase || !(params.brush.kind == BrushKind::Brush && profile.alpha >= 1.0f && !profile.flat &&
                                std::max(1, params.brush.size) <= kMaxHardTipSize);
    m_stroking = true;
}

void GlCanvasBackend::describe_stroke(Pass& pass) {
    const Brush& brush = m_params.brush;
    const BrushProfile& profile = m_planner->profile();
    pass.i1("u_kind", brush.kind == BrushKind::Blur ? 1 : brush.kind == BrushKind::Liquify ? 2 : 0);
    pass.i1("u_hard", m_reads ? 0 : 1);
    pass.i1("u_reads", m_reads ? 1 : 0);
    pass.i1("u_clipped", m_clipped ? 1 : 0);
    pass.i1("u_shape", profile.shape == BrushShape::Square ? 1 : 0);
    pass.i1("u_deposit", static_cast<int>(profile.deposit));
    pass.i1("u_follows", profile.follows_stroke ? 1 : 0);
    pass.i1("u_flat", profile.flat ? 1 : 0);
    pass.i1("u_blend", m_params.erase ? 2 : profile.blend == BlendMode::Multiply ? 1 : 0);
    pass.f1("u_feather", profile.feather);
    pass.f1("u_coverage", profile.coverage);
    pass.f1("u_alpha", profile.alpha);
    pass.f1("u_grain", profile.grain);
    pass.f1("u_density", profile.density);
    pass.f1("u_bristle", profile.bristle);
    pass.f1("u_ragged", profile.ragged);
    pass.f1("u_tint", profile.tint);
    pass.f1("u_wet_edge", profile.wet_edge);
    pass.i1("u_size", std::max(1, brush.size));
}

void GlCanvasBackend::bind_stamp_textures(Pass& pass, int stage) {
    // Every sampler reads something, and none reads the picture the pass writes.
    const gl::GlTexture& none = *m_dummy;
    const BrushProfile& profile = m_planner->profile();
    pass.texture("u_clip", 0, m_clipped ? *m_clip_texture : none);
    pass.texture("u_before", 1, m_reads ? *m_scratch : none);
    pass.texture("u_blurred", 2, m_params.brush.kind == BrushKind::Blur && m_blurred ? *m_blurred : none);
    pass.texture("u_laid", 3, stage == 0 && profile.flat && m_laid ? *m_laid : none);
}

RectI GlCanvasBackend::paint_stamp(const StampPlan& plan) {
    const RectI area = plan.area;
    if (area.empty()) return {};
    const timing::Scoped timed(timing::Stamps);
    const Brush& brush = m_params.brush;
    const BrushProfile& profile = m_planner->profile();
    const bool blur = brush.kind == BrushKind::Blur;
    const bool liquify = brush.kind == BrushKind::Liquify;

    // The pushing kind reads a margin around the stamp, as far as the tip moved.
    RectI under = area;
    if (liquify) {
        const int pad = ceil_to_int(std::max(std::abs(plan.push.x), std::abs(plan.push.y))) + 2;
        under = RectI{area.x - pad, area.y - pad, area.width + 2 * pad, area.height + 2 * pad}.intersected(bounds());
    }
    capture(under);
    if (blur) ensure_blurred(area);
    if (m_reads && !ensure_scratch(*m_canvas, under)) return {};

    const gl::Api& api = m_context->api();
    const auto describe = [&](Pass& pass, int stage) {
        if (!m_stroke_described) describe_stroke(pass);
        pass.i1("u_pass", stage);
        pass.i1("u_instanced", 0);
        pass.f2("u_center", plan.cx, plan.cy);
        pass.f1("u_radius", plan.tip.radius);
        pass.f1("u_cos", plan.tip.cos_a);
        pass.f1("u_sin", plan.tip.sin_a);
        pass.f1("u_nib", plan.tip.nib);
        pass.f1("u_path", plan.tip.path);
        pass.f1("u_bristle_width", plan.tip.bristle_width);
        pass.i1("u_seed", static_cast<int>(plan.tip.seed));
        pass.i1("u_salt", static_cast<int>(plan.tip.salt));
        pass.f4("u_paint", static_cast<float>(plan.paint.r), static_cast<float>(plan.paint.g),
                static_cast<float>(plan.paint.b), static_cast<float>(plan.paint.a));
        pass.f2("u_push", plan.push.x, plan.push.y);
        pass.i2("u_before_origin", under.x, under.y);
        pass.i2("u_before_size", under.width, under.height);
        bind_stamp_textures(pass, stage);
    };

    record(area);
    {
        Pass pass(*m_context, *m_programs->stamp, *m_canvas);
        if (!pass.ok()) return {};
        describe(pass, 0);
        m_stroke_described = true;
        pass.draw(area);
    }
    if (profile.flat) {
        // Records the ink now on the pixels, so the next stamp adds only what
        // goes beyond it.
        Pass pass(*m_context, *m_programs->stamp, *m_laid);
        if (pass.ok()) {
            api.Enable(gl::kBlend);
            api.BlendEquation(gl::kMax);
            describe(pass, 1);
            pass.draw(area);
            api.BlendEquation(gl::kFuncAdd);
            api.Disable(gl::kBlend);
        }
    }
    m_stroke_area = m_stroke_area.united(area);
    mark_dirty(area);
    return area;
}

void GlCanvasBackend::paint_hard(std::span<const StampPlan> plans) {
    if (plans.empty()) return;
    const timing::Scoped timed(timing::Stamps);
    if (m_recording) {
        std::vector<RectI> record_areas;
        record_areas.reserve(plans.size());
        for (const StampPlan& plan : plans) {
            if (!plan.area.empty()) record_areas.push_back(plan.area);
        }
        record_regions(record_areas);
    }
    // Where a hard tip reaches, the colour lands whole, so the order of its
    // stamps does not matter and many are drawn at once.
    for (std::size_t first = 0; first < plans.size(); first += gl_shaders::kStampBatch) {
        const std::size_t count = std::min<std::size_t>(gl_shaders::kStampBatch, plans.size() - first);
        std::vector<gl::Int> areas;
        std::vector<gl::Int> centers;
        areas.reserve(count * 4);
        centers.reserve(count * 4);
        for (const StampPlan& plan : plans.subspan(first, count)) {
            if (plan.area.empty()) continue;
            areas.insert(areas.end(), {plan.area.x, plan.area.y, plan.area.width, plan.area.height});
            centers.insert(centers.end(), {round_to_int(plan.cx * 2.0f), round_to_int(plan.cy * 2.0f), 0, 0});
            m_stroke_area = m_stroke_area.united(plan.area);
            mark_dirty(plan.area);
        }
        if (areas.empty()) continue;

        Pass pass(*m_context, *m_programs->stamp, *m_canvas);
        if (!pass.ok()) return;
        if (!m_stroke_described) describe_stroke(pass);
        m_stroke_described = true;
        const StampPlan& any = plans[first];
        pass.i1("u_pass", 0);
        pass.i1("u_instanced", 1);
        pass.f4("u_paint", static_cast<float>(any.paint.r), static_cast<float>(any.paint.g),
                static_cast<float>(any.paint.b), static_cast<float>(any.paint.a));
        pass.i2("u_before_origin", 0, 0);
        pass.i2("u_before_size", 1, 1);
        m_context->api().Uniform4iv(m_programs->stamp->uniform("u_areas"), static_cast<gl::SizeI>(areas.size() / 4),
                                    areas.data());
        m_context->api().Uniform4iv(m_programs->stamp->uniform("u_centers"),
                                    static_cast<gl::SizeI>(centers.size() / 4), centers.data());
        bind_stamp_textures(pass, 0);
        pass.draw_instances(static_cast<int>(areas.size() / 4));
    }
}

RectI GlCanvasBackend::plan_and_paint(const std::function<RectI(const BrushPlanner::Painter&)>& plan) {
    if (m_reads) return plan([this](const StampPlan& stamp) { return paint_stamp(stamp); });
    std::vector<StampPlan> stamps;
    const RectI area = plan([&](const StampPlan& stamp) {
        stamps.push_back(stamp);
        return stamp.area;
    });
    paint_hard(stamps);
    return area;
}

void GlCanvasBackend::ensure_blurred(RectI area) {
    area = area.intersected(bounds());
    if (area.empty()) return;
    if (!m_blurred) {
        m_blurred = gl::GlTexture::create_uninitialized(*m_context, width(), height());
        if (!m_blurred) return;
        m_blurred_columns = ceil_div(width(), kBlurChunkSize);
        m_blurred_done.assign(static_cast<std::size_t>(m_blurred_columns) * ceil_div(height(), kBlurChunkSize),
                              false);
    }
    // A quarter of the size: the blur reaches as far as half the brush, which
    // keeps its effect inside the tip the user can see.
    const int radius = std::max(1, m_params.brush.size / 4);
    const gl::GlContext::Scope scope(*m_context);

    for_each_tile(area, kBlurChunkSize, [&](int column, int row) {
        const std::size_t index = grid_index(column, row, m_blurred_columns);
        if (m_blurred_done[index]) return;
        m_blurred_done[index] = true;

        const RectI chunk = RectI{column * kBlurChunkSize, row * kBlurChunkSize, kBlurChunkSize, kBlurChunkSize}
                                .intersected(bounds());
        // Each of the four passes lets edge effects creep radius pixels
        // inwards, so a margin of twice the radius keeps them out of the chunk.
        const int margin = 2 * radius;
        const RectI window =
            RectI{chunk.x - margin, chunk.y - margin, chunk.width + 2 * margin, chunk.height + 2 * margin}
                .intersected(bounds());
        capture(window);
        const auto room = [&](std::unique_ptr<gl::GlTexture>& texture) {
            if (texture && texture->width() >= window.width && texture->height() >= window.height) return true;
            texture = gl::GlTexture::create_uninitialized(*m_context, std::max(window.width, texture ? texture->width() : 0),
                                                          std::max(window.height, texture ? texture->height() : 0));
            return texture != nullptr;
        };
        if (!room(m_blur_a) || !room(m_blur_b)) return;

        const auto run = [&](gl::GlTexture& target, RectI rect, const gl::GlTexture& source, Point2i source_origin,
                             Point2i output_origin, Point2i direction, bool first, bool last) {
            Pass pass(*m_context, *m_programs->blur, target);
            if (!pass.ok()) return;
            pass.texture("u_source", 0, source);
            pass.i2("u_source_origin", source_origin.x, source_origin.y);
            pass.i2("u_output_origin", output_origin.x, output_origin.y);
            pass.i2("u_window", window.width, window.height);
            pass.i2("u_direction", direction.x, direction.y);
            pass.i1("u_radius", radius);
            pass.i1("u_first", first ? 1 : 0);
            pass.i1("u_last", last ? 1 : 0);
            pass.draw(rect);
        };
        const RectI whole{0, 0, window.width, window.height};
        run(*m_blur_a, whole, *m_source, {window.x, window.y}, {0, 0}, {1, 0}, true, false);
        run(*m_blur_b, whole, *m_blur_a, {0, 0}, {0, 0}, {0, 1}, false, false);
        run(*m_blur_a, whole, *m_blur_b, {0, 0}, {0, 0}, {1, 0}, false, false);
        run(*m_blurred, chunk, *m_blur_a, {0, 0}, {window.x, window.y}, {0, 1}, false, true);
    });
}

RectI GlCanvasBackend::stroke_to(Point2f point) {
    if (!m_stroking) return {};
    const timing::Clock::time_point asked = timing::Clock::now();
    const gl::GlContext::Scope scope(*m_context);
    timing::add(timing::Context, timing::Clock::now() - asked);
    const SourceView view(*this);
    return plan_and_paint(
        [&](const BrushPlanner::Painter& paint) { return m_planner->stroke_to(bounds(), point, view, paint); });
}

RectI GlCanvasBackend::stroke_path(std::span<const Point2f> points) {
    if (!m_stroking || points.empty()) return {};
    const timing::Clock::time_point asked = timing::Clock::now();
    const gl::GlContext::Scope scope(*m_context);
    timing::add(timing::Context, timing::Clock::now() - asked);
    const SourceView view(*this);
    if (m_reads) {
        RectI area;
        for (const Point2f& point : points) {
            area = area.united(m_planner->stroke_to(
                bounds(), point, view, [this](const StampPlan& stamp) { return paint_stamp(stamp); }));
        }
        return area;
    }
    std::vector<StampPlan> stamps;
    RectI area;
    for (const Point2f& point : points) {
        area = area.united(m_planner->stroke_to(bounds(), point, view, [&](const StampPlan& stamp) {
            stamps.push_back(stamp);
            return stamp.area;
        }));
    }
    paint_hard(stamps);
    return area;
}

RectI GlCanvasBackend::end_stroke() {
    if (!m_stroking) return {};
    const timing::Scoped timed(timing::Finish);
    const gl::GlContext::Scope scope(*m_context);
    const SourceView view(*this);
    const RectI area =
        plan_and_paint([&](const BrushPlanner::Painter& paint) { return m_planner->finish(bounds(), view, paint); });
    if (m_laid) (void)m_laid->clear(m_stroke_area, kTransparent);
    reset_stroke_resources();
    m_stroke_area = {};
    return area;
}

void GlCanvasBackend::cancel_stroke() {
    if (!m_stroking) return;
    const gl::GlContext::Scope scope(*m_context);
    if (!m_captured.empty() && m_source) {
        // Puts back the squares the stroke reached, and only those: elsewhere the
        // source holds nothing.
        for_each_tile(m_stroke_area.intersected(bounds()), kUndoTileSize, [&](int column, int row) {
            if (!m_captured[grid_index(column, row, m_captured_columns)]) return;
            const RectI tile =
                RectI{column * kUndoTileSize, row * kUndoTileSize, kUndoTileSize, kUndoTileSize}.intersected(bounds());
            (void)m_canvas->copy_from(*m_source, tile, {tile.x, tile.y});
        });
    } else if (m_recording) {
        const std::vector<TileImage> tiles = end_recording();
        std::vector<RectI> areas;
        std::vector<PixelBuffer> pixels;
        areas.reserve(tiles.size());
        pixels.reserve(tiles.size());
        for (const TileImage& tile : tiles) {
            areas.push_back(tile.area);
            pixels.push_back(tile.pixels);
        }
        (void)m_canvas->upload_regions(areas, pixels);
    }
    if (m_laid) (void)m_laid->clear(m_stroke_area, kTransparent);
    mark_dirty(m_stroke_area);
    reset_stroke_resources();
    m_stroke_area = {};
}

RectI GlCanvasBackend::stamp(const Dab& dab) {
    begin_stroke(dab.params);
    const RectI area = stroke_to(dab.center).united(end_stroke());
    mark_dirty(area);
    return area;
}

RectI GlCanvasBackend::fill(Point2i seed, Rgba8 color, const SelectionMask* clip) {
    const timing::Scoped timed(timing::Fill);
    if (!bounds().contains(seed.x, seed.y)) return {};
    if (clip != nullptr && !clip->contains(seed.x, seed.y)) return {};
    if (const std::optional<RectI> area = fill_on_card(seed, color, clip)) {
        mark_dirty(*area);
        return *area;
    }
    return fill_on_processor(seed, color, clip);
}

std::optional<RectI> GlCanvasBackend::fill_on_card(Point2i seed, Rgba8 color, const SelectionMask* clip) {
    const gl::GlContext::Scope scope(*m_context);
    if (!scope.ok()) return std::nullopt;
    const PixelBuffer seed_pixel = m_canvas->read({seed.x, seed.y, 1, 1});
    if (seed_pixel.width() != 1) return std::nullopt;
    const Rgba8 target = seed_pixel.at(0, 0);
    if (target == color) return RectI{};
    if (!load_clip(clip)) return std::nullopt;

    const auto layer = [&] { return gl::GlTexture::create_uninitialized(*m_context, width(), height()); };
    std::unique_ptr<gl::GlTexture> base[2] = {layer(), layer()};
    std::unique_ptr<gl::GlTexture> scan[2] = {layer(), layer()};
    if (!base[0] || !base[1] || !scan[0] || !scan[1]) return std::nullopt;
    const gl::Api& api = m_context->api();
    const RectI whole = bounds();
    const Programs& programs = *m_programs;
    const int block_cols = ceil_div(width(), 64);

    // Keeps one framebuffer and vertex array bound across the flood passes.
    struct FloodDrawScope {
        const gl::Api& api;
        gl::UInt framebuffer;
        gl::UInt vertex_array;
        gl::UInt query = 0;
        unsigned bound_target = 0;
        unsigned bound_tex[2] = {0, 0};

        FloodDrawScope(const gl::Api& gl_api, gl::UInt fbo, gl::UInt vao)
            : api(gl_api), framebuffer(fbo), vertex_array(vao) {
            api.BindFramebuffer(gl::kDrawFramebuffer, framebuffer);
            api.BindVertexArray(vertex_array);
            api.GenQueries(1, &query);
        }

        ~FloodDrawScope() {
            if (query != 0) api.DeleteQueries(1, &query);
            api.BindVertexArray(0);
            for (unsigned unit = 0; unit < 2; ++unit) {
                if (bound_tex[unit] == 0) continue;
                api.ActiveTexture(gl::kTexture0 + unit);
                api.BindTexture(gl::kTexture2D, 0);
            }
            api.ActiveTexture(gl::kTexture0);
            api.FramebufferTexture2D(gl::kDrawFramebuffer, gl::kColorAttachment0, gl::kTexture2D, 0, 0);
            api.BindFramebuffer(gl::kDrawFramebuffer, 0);
        }

        void bind_tex(unsigned unit, const gl::GlProgram& prog, const char* name, const gl::GlTexture& tex) {
            if (bound_tex[unit] != tex.id()) {
                api.ActiveTexture(gl::kTexture0 + unit);
                api.BindTexture(gl::kTexture2D, tex.id());
                bound_tex[unit] = tex.id();
            }
            api.Uniform1i(prog.uniform(name), static_cast<int>(unit));
        }

        void bind_target(const gl::GlTexture& target) {
            for (unsigned unit = 0; unit < 2; ++unit) {
                if (bound_tex[unit] == target.id()) {
                    api.ActiveTexture(gl::kTexture0 + unit);
                    api.BindTexture(gl::kTexture2D, 0);
                    bound_tex[unit] = 0;
                }
            }
            if (bound_target != target.id()) {
                api.FramebufferTexture2D(gl::kDrawFramebuffer, gl::kColorAttachment0, gl::kTexture2D, target.id(), 0);
                bound_target = target.id();
            }
        }
    };

    {
        FloodDrawScope draw(api, m_context->draw_framebuffer(), m_context->vertex_array());
        api.Viewport(0, 0, width(), height());

        for (const gl::GlTexture* target : {base[0].get(), base[1].get(), scan[0].get(), scan[1].get()}) {
            draw.bind_target(*target);
            if (api.CheckFramebufferStatus(gl::kDrawFramebuffer) != gl::kFramebufferComplete) return std::nullopt;
        }

        const auto set_static = [&](const gl::GlProgram& prog) {
            prog.use();
            api.Uniform2i(prog.uniform("u_target"), width(), height());
            api.Uniform4i(prog.uniform("u_rect"), whole.x, whole.y, whole.width, whole.height);
        };

        set_static(*programs.fill_scan_start);
        api.Uniform2i(programs.fill_scan_start->uniform("u_size"), width(), height());
        set_static(*programs.fill_scan_step);
        api.Uniform2i(programs.fill_scan_step->uniform("u_size"), width(), height());
        set_static(*programs.fill_merge);
        set_static(*programs.fill_diff);
        set_static(*programs.fill_extent_blocks);
        api.Uniform4i(programs.fill_extent_blocks->uniform("u_rect"), 0, 0, block_cols, height());
        api.Uniform1i(programs.fill_extent_blocks->uniform("u_width"), width());

        set_static(*programs.fill_init);
        draw.bind_target(*base[0]);
        draw.bind_tex(0, *programs.fill_init, "u_canvas", *m_canvas);
        draw.bind_tex(1, *programs.fill_init, "u_clip", m_clipped ? *m_clip_texture : *m_dummy);
        api.Uniform4i(programs.fill_init->uniform("u_replaced"), target.r, target.g, target.b, target.a);
        api.Uniform2i(programs.fill_init->uniform("u_seed"), seed.x, seed.y);
        api.Uniform1i(programs.fill_init->uniform("u_clipped"), m_clipped ? 1 : 0);
        api.DrawArrays(gl::kTriangleStrip, 0, 4);

        int current = 0;

        // Spreads the fill along rows or columns as far as the open pixels run.
        const auto spread = [&](Point2i direction, int extent) {
            int from = 0;
            programs.fill_scan_start->use();
            draw.bind_target(*scan[0]);
            draw.bind_tex(0, *programs.fill_scan_start, "u_base", *base[current]);
            api.Uniform2i(programs.fill_scan_start->uniform("u_dir"), direction.x, direction.y);
            api.DrawArrays(gl::kTriangleStrip, 0, 4);

            programs.fill_scan_step->use();
            for (int step = 4; step < extent; step *= 4) {
                draw.bind_target(*scan[1 - from]);
                draw.bind_tex(0, *programs.fill_scan_step, "u_scan", *scan[from]);
                api.Uniform2i(programs.fill_scan_step->uniform("u_step"), direction.x * step, direction.y * step);
                api.DrawArrays(gl::kTriangleStrip, 0, 4);
                from = 1 - from;
            }

            programs.fill_merge->use();
            draw.bind_target(*base[1 - current]);
            draw.bind_tex(0, *programs.fill_merge, "u_base", *base[current]);
            draw.bind_tex(1, *programs.fill_merge, "u_scan", *scan[from]);
            api.DrawArrays(gl::kTriangleStrip, 0, 4);
        };

        // Checks whether vertical spread changed the horizontally closed set.
        const auto differ = [&](const gl::GlTexture& a, const gl::GlTexture& b) {
            programs.fill_diff->use();
            draw.bind_target(*scan[0]);
            draw.bind_tex(0, *programs.fill_diff, "u_a", a);
            draw.bind_tex(1, *programs.fill_diff, "u_b", b);
            api.BeginQuery(gl::kAnySamplesPassed, draw.query);
            api.DrawArrays(gl::kTriangleStrip, 0, 4);
            api.EndQuery(gl::kAnySamplesPassed);
            gl::UInt any = 0;
            api.GetQueryObjectuiv(draw.query, gl::kQueryResult, &any);
            return any != 0;
        };

        for (int round = 0; round < kMaxFloodRounds; ++round) {
            spread({1, 0}, width());
            current = 1 - current;
            spread({0, 1}, height());
            const bool changed = differ(*base[current], *base[1 - current]);
            current = 1 - current;
            if (!changed) break;
        }

        // Summarizes 64-pixel blocks into scan[0] before reducing each row.
        programs.fill_extent_blocks->use();
        draw.bind_target(*scan[0]);
        draw.bind_tex(0, *programs.fill_extent_blocks, "u_base", *base[current]);
        api.DrawArrays(gl::kTriangleStrip, 0, 4);
        if (m_context->take_error()) return std::nullopt;

        // Re-anchor current so fill_extent and fill_paint below use the final mask.
        base[0].swap(base[current]);
    }
    const int current = 0;

    // The first and last filled pixel of each row give the area.
    std::unique_ptr<gl::GlTexture> rows = gl::GlTexture::create_uninitialized(*m_context, 1, height());
    if (!rows) return std::nullopt;
    {
        Pass pass(*m_context, *programs.fill_extent, *rows);
        if (!pass.ok()) return std::nullopt;
        pass.texture("u_blocks", 0, *scan[0]);
        pass.i1("u_blocks_count", block_cols);
        pass.draw({0, 0, 1, height()});
    }
    const PixelBuffer extents = rows->read({0, 0, 1, height()});
    if (extents.height() != height()) return std::nullopt;
    RectI area;
    for (int y = 0; y < height(); ++y) {
        const Rgba8 row = extents.at(0, y);
        const int first = row.r | (row.g << 8);
        const int last = row.b | (row.a << 8);
        if (last == 0) continue;
        area = area.united({first - 1, y, last - first + 1, 1});
    }
    if (area.empty()) return RectI{};

    record(area);
    Pass pass(*m_context, *programs.fill_paint, *m_canvas);
    if (!pass.ok()) return std::nullopt;
    pass.texture("u_base", 0, *base[current]);
    pass.f4("u_color", unit_of(color.r), unit_of(color.g), unit_of(color.b), unit_of(color.a));
    pass.draw(area);
    return area;
}

RectI GlCanvasBackend::fill_on_processor(Point2i seed, Rgba8 color, const SelectionMask* clip) {
    const PixelBuffer pixels = m_canvas->read(bounds());
    if (pixels.width() != width() || pixels.height() != height()) return {};
    CpuCanvasBackend processor(width(), height(), kTransparent);
    processor.write_region(bounds(), pixels);
    const RectI area = processor.fill(seed, color, clip);
    if (area.empty()) return {};
    record(area);
    (void)m_canvas->upload(area, processor.read_region(area));
    mark_dirty(area);
    return area;
}

bool GlCanvasBackend::upload_mask(std::unique_ptr<gl::GlTexture>& texture, int width, int height,
                                  const std::vector<std::uint8_t>& cells) {
    texture = gl::GlTexture::create_uninitialized(*m_context, width, height);
    return texture != nullptr && texture->upload({0, 0, width, height}, mask_picture(cells, width, height));
}

RectI GlCanvasBackend::floating_footprint() const {
    if (!m_floating) return {};
    return m_floating_state.position.united(m_floating_state.origin).intersected(bounds());
}

void GlCanvasBackend::set_floating(const FloatingContents* contents, std::optional<Rgba8> transparent) {
    if (contents == nullptr || contents->empty()) {
        if (!m_floating) return;
        m_display_stale = m_display_stale.united(floating_footprint());
        m_levels_stale = bounds();
        m_floating = false;
        m_floating_state = {};
        m_floating_content.reset();
        m_floating_mask.reset();
        m_floating_origin.reset();
        return;
    }

    const FloatingContents& held = m_floating_state;
    const bool same_content = m_floating && held.content == contents->content;
    const bool same_mask = m_floating && same_content && held.mask == contents->mask;
    const bool same_origin =
        m_floating && held.origin == contents->origin && held.origin_mask == contents->origin_mask;
    const RectI before = floating_footprint();

    bool ok = true;
    if (!same_content) {
        m_floating_content = gl::GlTexture::create_uninitialized(*m_context, contents->content.width(),
                                                                 contents->content.height());
        ok = m_floating_content && m_floating_content->upload(contents->content.bounds(), contents->content);
    }
    if (ok && !same_mask)
        ok = upload_mask(m_floating_mask, contents->content.width(), contents->content.height(), contents->mask);
    if (ok && !same_origin) {
        m_floating_origin.reset();
        if (!contents->origin.empty() && !contents->origin_mask.empty())
            ok = upload_mask(m_floating_origin, contents->origin.width, contents->origin.height,
                             contents->origin_mask);
    }
    if (!ok) {
        std::fprintf(stderr, "ls_paint: the graphics card cannot hold the floating selection\n");
        m_floating = false;
        m_floating_state = {};
        m_display_stale = m_display_stale.united(before);
        return;
    }

    // Only what the card draws from is kept, and the large parts only when they
    // have changed, so moving the contents costs no copying.
    FloatingContents& state = m_floating_state;
    state.content = contents->content;
    if (!same_mask) state.mask = contents->mask;
    if (!same_origin) state.origin_mask = contents->origin_mask;
    state.position = contents->position;
    state.origin = contents->origin;
    state.fill = contents->fill;
    // The display has not been following the canvas while nothing floated, so
    // all of it is brought up to date when the contents first lift.
    if (!m_floating) m_display_stale = bounds();
    m_floating = true;
    m_transparent = transparent;
    m_display_stale = m_display_stale.united(before).united(floating_footprint());
    m_levels_stale = m_levels_stale.united(before).united(floating_footprint());
}

void GlCanvasBackend::compose(RectI region) const {
    region = region.intersected(bounds());
    if (region.empty() || !m_floating) return;
    // A layer that has just been made holds nothing yet.
    const bool fresh = !m_display || m_display->width() != width() || m_display->height() != height();
    if (!ensure_layer(m_display, kTransparent)) return;
    if (fresh) region = bounds();
    const FloatingContents& block = m_floating_state;
    Pass pass(*m_context, *m_programs->compose, *m_display);
    if (!pass.ok()) return;
    pass.texture("u_canvas", 0, *m_canvas);
    pass.texture("u_content", 1, *m_floating_content);
    pass.texture("u_mask", 2, *m_floating_mask);
    pass.texture("u_origin_mask", 3, m_floating_origin ? *m_floating_origin : *m_floating_mask);
    pass.i4("u_position", block.position.x, block.position.y, block.position.width, block.position.height);
    pass.i2("u_content_size", m_floating_content->width(), m_floating_content->height());
    pass.i4("u_origin", block.origin.x, block.origin.y, block.origin.width, block.origin.height);
    pass.f4("u_fill", unit_of(block.fill.r), unit_of(block.fill.g), unit_of(block.fill.b), unit_of(block.fill.a));
    pass.i1("u_has_origin", m_floating_origin ? 1 : 0);
    const Rgba8 left_out = m_transparent.value_or(kTransparent);
    pass.i4("u_transparent", left_out.r, left_out.g, left_out.b, m_transparent ? 1 : 0);
    pass.draw(region);
}

PixelBuffer GlCanvasBackend::read_display(RectI region) const {
    region = region.intersected(bounds());
    if (!m_floating) return m_canvas->read(region);
    // The whole of the stale part is brought up to date, not just the part that
    // is read, so the picture the display holds stays whole.
    compose(m_display_stale.united(region));
    m_display_stale = {};
    return m_display ? m_display->read(region) : m_canvas->read(region);
}

PixelBuffer GlCanvasBackend::read_reduced(RectI area, int factor) const {
    area = area.intersected(bounds());
    if (area.empty() || factor < 2) return {};
    if (m_floating) {
        compose(m_display_stale.united(area));
        m_display_stale = {};
        if (!m_display) return {};
    }
    const int columns = ceil_div(area.width, factor);
    const int rows = ceil_div(area.height, factor);
    if (!m_reduced || m_reduced->width() < columns || m_reduced->height() < rows) {
        m_reduced = gl::GlTexture::create_uninitialized(*m_context, std::max(columns, m_reduced ? m_reduced->width() : 0),
                                                        std::max(rows, m_reduced ? m_reduced->height() : 0));
        if (!m_reduced) return {};
    }
    {
        Pass pass(*m_context, *m_programs->reduce, *m_reduced);
        if (!pass.ok()) return {};
        pass.texture("u_source", 0, m_floating ? *m_display : *m_canvas);
        pass.i4("u_area", area.x, area.y, area.width, area.height);
        pass.i1("u_factor", factor);
        pass.i1("u_premultiply", 0);
        pass.draw({0, 0, columns, rows});
    }
    return m_reduced->read({0, 0, columns, rows});
}

void GlCanvasBackend::present() {
    if (!m_floating || m_display_stale.empty()) return;
    compose(m_display_stale);
    m_display_stale = {};
}

void GlCanvasBackend::update_levels(int levels) {
    while (static_cast<int>(m_levels.size()) < levels) {
        const int level = static_cast<int>(m_levels.size()) + 1;
        const int factor = 1 << level;
        m_levels.push_back(
            gl::GlTexture::create_uninitialized(*m_context, ceil_div(width(), factor), ceil_div(height(), factor)));
        m_level_whole.push_back(true);
    }
    const gl::GlTexture* source = m_floating && m_display ? m_display.get() : m_canvas.get();
    RectI stale = m_levels_stale;
    int source_width = width();
    int source_height = height();
    for (int level = 1; level <= levels; ++level) {
        gl::GlTexture* target = m_levels[static_cast<std::size_t>(level - 1)].get();
        if (target == nullptr) return;
        const std::size_t index = static_cast<std::size_t>(level - 1);
        // The cells of this level that the changed pixels fall in.
        RectI cells = m_level_whole[index] ? RectI{0, 0, target->width(), target->height()}
                                           : RectI{stale.x / 2, stale.y / 2, ceil_div(stale.right(), 2) - stale.x / 2,
                                                   ceil_div(stale.bottom(), 2) - stale.y / 2};
        cells = cells.intersected({0, 0, target->width(), target->height()});
        stale = stale.empty() ? RectI{} : cells;
        if (m_level_whole[index]) stale = cells;
        m_level_whole[index] = false;
        if (!cells.empty()) {
            Pass pass(*m_context, *m_programs->reduce, *target);
            if (!pass.ok()) return;
            pass.texture("u_source", 0, *source);
            pass.i4("u_area", 0, 0, source_width, source_height);
            pass.i1("u_factor", 2);
            pass.i1("u_premultiply", 0);
            pass.draw(cells);
        }
        if (m_translucent) {
            if (m_weighted_levels.size() <= index) m_weighted_levels.resize(index + 1);
            std::unique_ptr<gl::GlTexture>& weighted = m_weighted_levels[index];
            RectI redo = cells;
            if (!weighted) {
                weighted = gl::GlTexture::create_uninitialized(*m_context, target->width(), target->height());
                redo = {0, 0, target->width(), target->height()};
            }
            if (weighted && !redo.empty()) {
                Pass pass(*m_context, *m_programs->reduce, *weighted);
                if (!pass.ok()) return;
                pass.texture("u_source", 0, *source);
                pass.i4("u_area", 0, 0, source_width, source_height);
                pass.i1("u_factor", 2);
                pass.i1("u_premultiply", 1);
                pass.draw(redo);
            }
        }
        source = target;
        source_width = target->width();
        source_height = target->height();
    }
}

void GlCanvasBackend::update_weighted(RectI region) {
    region = region.intersected(bounds());
    if (!m_weighted || m_weighted->width() != width() || m_weighted->height() != height()) {
        m_weighted = gl::GlTexture::create_uninitialized(*m_context, width(), height());
        region = bounds();
    }
    if (!m_weighted || region.empty()) return;
    Pass pass(*m_context, *m_programs->reduce, *m_weighted);
    if (!pass.ok()) return;
    pass.texture("u_source", 0, m_floating && m_display ? *m_display : *m_canvas);
    pass.i4("u_area", 0, 0, width(), height());
    pass.i1("u_factor", 1);
    pass.i1("u_premultiply", 1);
    pass.draw(region);
}

void GlCanvasBackend::set_translucent(bool translucent) {
    if (translucent == m_translucent) return;
    m_translucent = translucent;
    const gl::GlContext::Scope scope(*m_context);
    m_weighted.reset();
    m_weighted_levels.clear();
}

TextureHandle GlCanvasBackend::display_texture(int level) {
    const gl::GlContext::Scope scope(*m_context);
    if (!scope.ok()) return {};
    present();
    level = std::max(0, level);
    {
        const timing::Scoped timed(timing::Levels);
        // Every copy that exists is kept up to date, not only the one asked for.
        if (level > 0 || !m_levels.empty()) update_levels(std::max(level, static_cast<int>(m_levels.size())));
        if (m_translucent) update_weighted(m_levels_stale);
    }
    m_levels_stale = {};
    const std::size_t copy = static_cast<std::size_t>(std::max(level - 1, 0));
    const gl::GlTexture* shown = nullptr;
    if (level == 0) {
        shown = m_translucent ? m_weighted.get() : m_floating && m_display ? m_display.get() : m_canvas.get();
    } else if (m_translucent) {
        shown = copy < m_weighted_levels.size() ? m_weighted_levels[copy].get() : nullptr;
    } else {
        shown = m_levels[copy].get();
    }
    if (shown == nullptr) return {};
    // Whoever draws with the texture does so from another context, so what was
    // drawn here has to have finished first.
    {
        const timing::Scoped timed(timing::GpuWait);
        m_context->api().Finish();
    }
    return TextureHandle{shown->id(), shown->width(), shown->height()};
}

namespace {

// The numbers an instance of a rectangle takes in the shader's array.
constexpr std::size_t kRectInts = 4;

// The part of `canvas` that `art` reaches.
RectI art_region(const FlatArt& art, RectI canvas) {
    RectI region;
    for (const FlatLayer& layer : art.layers) {
        for (const RectI& rect : layer.rects) region = region.united(rect.intersected(canvas));
    }
    if (art.repair && !region.empty()) region = region.united(art.repair->intersected(canvas));
    return region;
}

// Whether the art closes gaps between two of its colors.
bool repairs_gaps(const FlatArt& art) {
    return art.repair.has_value() && art.layers.size() >= 2;
}

}  // namespace

bool GlCanvasBackend::can_paint_art(const FlatArt& art) const noexcept {
    if (!m_programs || !m_programs->art_rect) return false;
    return !repairs_gaps(art) || (m_programs->art_repair && m_programs->art_compose);
}

bool GlCanvasBackend::draw_art_layers(gl::GlTexture& target, Point2i origin, const FlatArt& art, bool* drew) {
    const RectI extent{origin.x, origin.y, target.width(), target.height()};
    const gl::Api& api = m_context->api();
    for (const FlatLayer& layer : art.layers) {
        std::vector<gl::Int> rects;
        rects.reserve(layer.rects.size() * kRectInts);
        for (const RectI& raw : layer.rects) {
            const RectI rect = raw.intersected(extent);
            if (!rect.empty()) rects.insert(rects.end(), {rect.x, rect.y, rect.width, rect.height});
        }
        if (rects.empty()) continue;

        Pass pass(*m_context, *m_programs->art_rect, target);
        if (!pass.ok()) return false;
        pass.f4("u_color", static_cast<float>(layer.color.r), static_cast<float>(layer.color.g),
                static_cast<float>(layer.color.b), static_cast<float>(layer.color.a));
        pass.i2("u_origin", origin.x, origin.y);
        pass.i1("u_clipped", m_clipped ? 1 : 0);
        pass.texture("u_clip", 0, m_clipped ? *m_clip_texture : *m_dummy);
        const std::size_t total = rects.size() / kRectInts;
        for (std::size_t first = 0; first < total; first += gl_shaders::kArtBatch) {
            const std::size_t count = std::min<std::size_t>(gl_shaders::kArtBatch, total - first);
            api.Uniform4iv(m_programs->art_rect->uniform("u_rects"), static_cast<gl::SizeI>(count),
                           rects.data() + first * kRectInts);
            pass.draw_instances(static_cast<int>(count));
            if (drew != nullptr) *drew = true;
        }
    }
    return true;
}

bool GlCanvasBackend::repair_art(const gl::GlTexture& layer, gl::GlTexture& repaired, Point2i origin,
                                 const FlatArt& art) {
    const RectI extent{origin.x, origin.y, layer.width(), layer.height()};
    const RectI area = art.repair->intersected(extent);
    Pass pass(*m_context, *m_programs->art_repair, repaired);
    if (!pass.ok()) return false;
    const Rgba8 fill = art.layers[0].color;
    const Rgba8 outline = art.layers[1].color;
    pass.texture("u_layer", 0, layer);
    pass.texture("u_clip", 1, m_clipped ? *m_clip_texture : *m_dummy);
    pass.i1("u_clipped", m_clipped ? 1 : 0);
    pass.i2("u_origin", origin.x, origin.y);
    pass.i4("u_area", area.x - origin.x, area.y - origin.y, std::max(area.width, 0), std::max(area.height, 0));
    pass.i4("u_fill", fill.r, fill.g, fill.b, fill.a);
    pass.i4("u_outline", outline.r, outline.g, outline.b, outline.a);
    pass.i1("u_reach", kGapRepairReach);
    pass.draw({0, 0, repaired.width(), repaired.height()});
    return true;
}

std::optional<RectI> GlCanvasBackend::paint_art(const FlatArt& art, const SelectionMask* clip) {
    if (m_stroking || !can_paint_art(art)) return std::nullopt;
    const gl::GlContext::Scope scope(*m_context);
    if (!scope.ok()) return std::nullopt;
    const RectI region = art_region(art, bounds());
    if (region.empty()) return RectI{};
    if (!load_clip(clip)) return std::nullopt;

    const bool repairs = repairs_gaps(art);
    std::unique_ptr<gl::GlTexture> drawn;
    std::unique_ptr<gl::GlTexture> repaired;
    if (repairs) {
        drawn = gl::GlTexture::create(*m_context, region.width, region.height, kTransparent);
        repaired = gl::GlTexture::create_uninitialized(*m_context, region.width, region.height);
        if (!drawn || !repaired) return std::nullopt;
    }

    if (m_recording) {
        // The repair reaches a little past what is drawn.
        const int reach = repairs ? kGapRepairReach : 0;
        std::vector<RectI> areas;
        for (const FlatLayer& layer : art.layers) {
            for (const RectI& rect : layer.rects) areas.push_back(rect.grown(reach));
        }
        record_regions(areas);
    }

    if (!repairs) {
        bool drew = false;
        // Once the canvas is touched it counts as painted, so undo still works.
        if (!draw_art_layers(*m_canvas, {0, 0}, art, &drew) && !drew) return std::nullopt;
    } else {
        const Point2i origin{region.x, region.y};
        if (!draw_art_layers(*drawn, origin, art) || !repair_art(*drawn, *repaired, origin, art))
            return std::nullopt;
        Pass pass(*m_context, *m_programs->art_compose, *m_canvas);
        if (!pass.ok()) return std::nullopt;
        pass.texture("u_layer", 0, *repaired);
        pass.i2("u_origin", origin.x, origin.y);
        pass.draw(region);
    }
    mark_dirty(region);
    return region;
}

bool GlCanvasBackend::show_art(const FlatArt& art, RectI area, const SelectionMask* clip) {
    area = area.intersected(bounds());
    if (area.empty() || !can_paint_art(art)) return false;
    const gl::GlContext::Scope scope(*m_context);
    if (!scope.ok() || !load_clip(clip)) return false;

    // A picture of the right size is drawn over again; any other is made anew.
    const auto prepare = [&](std::unique_ptr<gl::GlTexture>& picture) {
        if (picture && picture->width() == area.width && picture->height() == area.height)
            return picture->clear(picture->bounds(), kTransparent);
        picture = gl::GlTexture::create(*m_context, area.width, area.height, kTransparent);
        return picture != nullptr;
    };
    const Point2i origin{area.x, area.y};
    bool drawn = prepare(m_art);
    if (drawn && repairs_gaps(art)) {
        drawn = prepare(m_art_drawn) && draw_art_layers(*m_art_drawn, origin, art) &&
                repair_art(*m_art_drawn, *m_art, origin, art);
    } else if (drawn) {
        m_art_drawn.reset();
        drawn = draw_art_layers(*m_art, origin, art);
    }
    if (!drawn) m_art.reset();
    return drawn;
}

TextureHandle GlCanvasBackend::art_texture() {
    const gl::GlContext::Scope scope(*m_context);
    if (!m_art || !scope.ok()) return {};
    // The display draws with the texture from another context.
    m_context->api().Finish();
    return TextureHandle{m_art->id(), m_art->width(), m_art->height()};
}

void GlCanvasBackend::hide_art() {
    if (!m_art && !m_art_drawn) return;
    const gl::GlContext::Scope scope(*m_context);
    m_art.reset();
    m_art_drawn.reset();
}

RectI GlCanvasBackend::clear(RectI region, Rgba8 color) {
    region = region.intersected(bounds());
    record(region);
    if (!m_canvas->clear(region, color)) return {};
    mark_dirty(region);
    return region;
}

PixelBuffer GlCanvasBackend::read_region(RectI region) const {
    return m_canvas->read(region.intersected(bounds()));
}

void GlCanvasBackend::write_region(RectI region, const PixelBuffer& source) {
    write_regions({&region, 1}, {&source, 1});
}

void GlCanvasBackend::write_regions(std::span<const RectI> regions, std::span<const PixelBuffer> sources) {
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

void GlCanvasBackend::resize(int width, int height, Rgba8 fill) {
    if (width == this->width() && height == this->height()) return;
    cancel_stroke();
    // What was recorded no longer fits the canvas.
    m_recording = false;
    m_recorded.clear();
    if (!m_canvas->resize(width, height, fill)) {
        std::fprintf(stderr, "ls_paint: the graphics card cannot hold a %dx%d canvas, keeping %dx%d\n", width,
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
