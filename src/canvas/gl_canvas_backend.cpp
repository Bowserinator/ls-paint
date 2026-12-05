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
    std::unique_ptr<gl::GlProgram> fill_extent;
    std::unique_ptr<gl::GlProgram> fill_paint;
    std::unique_ptr<gl::GlProgram> compose;
    std::unique_ptr<gl::GlProgram> reduce;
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
        !build(programs->fill_extent, gl_shaders::kFillExtent) ||
        !build(programs->fill_paint, gl_shaders::kFillPaint) || !build(programs->compose, gl_shaders::kCompose))
        return nullptr;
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
    if (!m_recording) return;
    const int columns = ceil_div(width(), kUndoTileSize);
    for_each_tile(area.intersected(bounds()), kUndoTileSize, [&](int column, int row) {
        const std::size_t index = grid_index(column, row, columns);
        if (m_recorded_tiles[index]) return;
        const RectI tile =
            RectI{column * kUndoTileSize, row * kUndoTileSize, kUndoTileSize, kUndoTileSize}.intersected(bounds());
        std::unique_ptr<gl::PendingRead> read = m_canvas->read_async(tile);
        if (!read) return;
        m_recorded_tiles[index] = true;
        m_recorded.push_back({tile, std::move(read)});
    });
}

void GlCanvasBackend::begin_recording() {
    m_recording = true;
    m_recorded.clear();
    m_recorded_tiles.assign(static_cast<std::size_t>(ceil_div(width(), kUndoTileSize)) *
                                static_cast<std::size_t>(ceil_div(height(), kUndoTileSize)),
                            false);
}

std::vector<TileImage> GlCanvasBackend::end_recording() {
    std::vector<TileImage> tiles;
    tiles.reserve(m_recorded.size());
    for (RecordedTile& tile : m_recorded) tiles.push_back({tile.area, tile.read->take()});
    m_recorded.clear();
    m_recorded_tiles.clear();
    m_recording = false;
    return tiles;
}

std::vector<PixelBuffer> GlCanvasBackend::read_regions(std::span<const RectI> regions) const {
    // Every read is started before the first is collected, so the card works
    // them out together.
    std::vector<std::unique_ptr<gl::PendingRead>> reads;
    reads.reserve(regions.size());
    for (const RectI& region : regions) reads.push_back(m_canvas->read_async(region.intersected(bounds())));
    std::vector<PixelBuffer> pictures;
    pictures.reserve(regions.size());
    for (auto& read : reads) pictures.push_back(read ? read->take() : PixelBuffer{});
    return pictures;
}

bool GlCanvasBackend::ensure_layer(std::unique_ptr<gl::GlTexture>& texture) const {
    if (texture && texture->width() == width() && texture->height() == height()) return true;
    texture = gl::GlTexture::create(*m_context, width(), height(), kTransparent);
    return texture != nullptr;
}

bool GlCanvasBackend::load_clip(const SelectionMask* clip) {
    m_clipped = clip != nullptr && clip->active() && !clip->empty();
    if (!m_clipped) return true;
    // The texture already holds this selection when nothing has changed it.
    if (m_clip_texture && m_clip_texture->width() == width() && m_clip_texture->height() == height() &&
        m_clip_revision == clip->revision())
        return true;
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
    if (area.empty() || !m_source) return;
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
        m_scratch = gl::GlTexture::create(*m_context, wide, high, kTransparent);
        if (!m_scratch) return false;
    }
    return m_scratch->copy_from(source, area, {0, 0});
}

void GlCanvasBackend::begin_stroke(const BrushParams& params) {
    cancel_stroke();
    m_params = params;
    m_stroke_area = {};
    if (!ensure_layer(m_source) || !load_clip(params.clip)) return;
    m_captured_columns = ceil_div(width(), kUndoTileSize);
    m_captured.assign(static_cast<std::size_t>(m_captured_columns) * ceil_div(height(), kUndoTileSize), false);
    m_planner.emplace(params.brush, params.color);
    m_stroke_described = false;
    if (m_planner->profile().flat && !ensure_layer(m_laid)) {
        m_planner.reset();
        return;
    }
    // A tip whose stamps put the colour on whole needs nothing of what is under it.
    const BrushProfile& profile = m_planner->profile();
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
            record(plan.area);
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
        m_blurred = gl::GlTexture::create(*m_context, width(), height(), kTransparent);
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
            texture = gl::GlTexture::create(*m_context, std::max(window.width, texture ? texture->width() : 0),
                                            std::max(window.height, texture ? texture->height() : 0), kTransparent);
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
    const gl::GlContext::Scope scope(*m_context);
    const SourceView view(*this);
    return plan_and_paint(
        [&](const BrushPlanner::Painter& paint) { return m_planner->stroke_to(bounds(), point, view, paint); });
}

RectI GlCanvasBackend::end_stroke() {
    if (!m_stroking) return {};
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
    // Puts back the squares the stroke reached, and only those: elsewhere the
    // source holds nothing.
    for_each_tile(m_stroke_area.intersected(bounds()), kUndoTileSize, [&](int column, int row) {
        if (!m_captured[grid_index(column, row, m_captured_columns)]) return;
        const RectI tile =
            RectI{column * kUndoTileSize, row * kUndoTileSize, kUndoTileSize, kUndoTileSize}.intersected(bounds());
        (void)m_canvas->copy_from(*m_source, tile, {tile.x, tile.y});
    });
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

    const auto layer = [&] { return gl::GlTexture::create(*m_context, width(), height(), kTransparent); };
    std::unique_ptr<gl::GlTexture> base[2] = {layer(), layer()};
    std::unique_ptr<gl::GlTexture> scan[2] = {layer(), layer()};
    if (!base[0] || !base[1] || !scan[0] || !scan[1]) return std::nullopt;
    const gl::Api& api = m_context->api();
    const RectI whole = bounds();
    const Programs& programs = *m_programs;

    {
        Pass pass(*m_context, *programs.fill_init, *base[0]);
        if (!pass.ok()) return std::nullopt;
        pass.texture("u_canvas", 0, *m_canvas);
        pass.texture("u_clip", 1, m_clipped ? *m_clip_texture : *m_dummy);
        pass.i4("u_replaced", target.r, target.g, target.b, target.a);
        pass.i2("u_seed", seed.x, seed.y);
        pass.i1("u_clipped", m_clipped ? 1 : 0);
        pass.draw(whole);
    }

    gl::UInt query = 0;
    api.GenQueries(1, &query);
    int current = 0;
    bool failed = false;

    // Spreads the fill along rows or columns as far as the open pixels run.
    const auto spread = [&](Point2i direction, int extent) {
        int from = 0;
        {
            Pass pass(*m_context, *programs.fill_scan_start, *scan[0]);
            if (!pass.ok()) { failed = true; return; }
            pass.texture("u_base", 0, *base[current]);
            pass.draw(whole);
        }
        for (int step = 1; step < extent; step *= 2) {
            Pass pass(*m_context, *programs.fill_scan_step, *scan[1 - from]);
            if (!pass.ok()) { failed = true; return; }
            pass.texture("u_scan", 0, *scan[from]);
            pass.i2("u_size", width(), height());
            pass.i2("u_step", direction.x * step, direction.y * step);
            pass.draw(whole);
            from = 1 - from;
        }
        Pass pass(*m_context, *programs.fill_merge, *base[1 - current]);
        if (!pass.ok()) { failed = true; return; }
        pass.texture("u_base", 0, *base[current]);
        pass.texture("u_scan", 1, *scan[from]);
        pass.draw(whole);
    };
    // Whether the pictures of what is filled differ.
    const auto differ = [&](const gl::GlTexture& a, const gl::GlTexture& b) {
        Pass pass(*m_context, *programs.fill_diff, *scan[0]);
        if (!pass.ok()) { failed = true; return false; }
        pass.texture("u_a", 0, a);
        pass.texture("u_b", 1, b);
        api.BeginQuery(gl::kAnySamplesPassed, query);
        pass.draw(whole);
        api.EndQuery(gl::kAnySamplesPassed);
        gl::UInt any = 0;
        api.GetQueryObjectuiv(query, gl::kQueryResult, &any);
        return any != 0;
    };

    for (int round = 0; round < kMaxFloodRounds && !failed; ++round) {
        spread({1, 0}, width());
        bool changed = !failed && differ(*base[current], *base[1 - current]);
        current = 1 - current;
        spread({0, 1}, height());
        changed = (!failed && differ(*base[current], *base[1 - current])) || changed;
        current = 1 - current;
        if (!changed) break;
    }
    api.DeleteQueries(1, &query);
    if (failed || m_context->take_error()) return std::nullopt;

    // The first and last filled pixel of each row give the area.
    std::unique_ptr<gl::GlTexture> rows = gl::GlTexture::create(*m_context, 1, height(), kTransparent);
    if (!rows) return std::nullopt;
    {
        Pass pass(*m_context, *programs.fill_extent, *rows);
        if (!pass.ok()) return std::nullopt;
        pass.texture("u_base", 0, *base[current]);
        pass.i1("u_width", width());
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
    texture = gl::GlTexture::create(*m_context, width, height, kTransparent);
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
        m_floating_content = gl::GlTexture::create(*m_context, contents->content.width(),
                                                   contents->content.height(), kTransparent);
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

    m_floating_state = *contents;
    m_floating = true;
    m_transparent = transparent;
    m_display_stale = m_display_stale.united(before).united(floating_footprint());
    m_levels_stale = m_levels_stale.united(before).united(floating_footprint());
}

void GlCanvasBackend::compose(RectI region) const {
    region = region.intersected(bounds());
    if (region.empty() || !m_floating) return;
    if (!ensure_layer(m_display)) return;
    const FloatingContents& block = m_floating_state;
    Pass pass(*m_context, *m_programs->compose, *m_display);
    if (!pass.ok()) return;
    pass.texture("u_canvas", 0, *m_canvas);
    pass.texture("u_content", 1, *m_floating_content);
    pass.texture("u_mask", 2, *m_floating_mask);
    pass.texture("u_origin_mask", 3, m_floating_origin ? *m_floating_origin : *m_floating_mask);
    pass.i4("u_position", block.position.x, block.position.y, block.position.width, block.position.height);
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
        m_reduced = gl::GlTexture::create(*m_context, std::max(columns, m_reduced ? m_reduced->width() : 0),
                                          std::max(rows, m_reduced ? m_reduced->height() : 0), kTransparent);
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
        m_levels.push_back(gl::GlTexture::create(*m_context, ceil_div(width(), factor), ceil_div(height(), factor),
                                                 kTransparent));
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
                weighted = gl::GlTexture::create(*m_context, target->width(), target->height(), kTransparent);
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
        m_weighted = gl::GlTexture::create(*m_context, width(), height(), kTransparent);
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
    // Every copy that exists is kept up to date, not only the one asked for.
    if (level > 0 || !m_levels.empty()) update_levels(std::max(level, static_cast<int>(m_levels.size())));
    if (m_translucent) update_weighted(m_levels_stale);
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
    m_context->api().Finish();
    return TextureHandle{shown->id(), shown->width(), shown->height()};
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
    if (region.empty()) return;
    record(RectI{region.x, region.y, source.width(), source.height()});
    if (!m_canvas->upload(region, source)) return;
    mark_dirty(region);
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
