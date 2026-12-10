#include "engine/gl/gl_internal.hpp"

namespace lsp {

namespace {

// The widest tip whose edge the card places on exactly the pixels the
// processor does.
constexpr int kMaxHardTipSize = 2048;
// Pixels a side of the squares of the stroke's source that a tip picking up
// colour reads at a time.
constexpr int kPickupTileSize = 64;

std::uint64_t tile_key(int column, int row) {
    return (static_cast<std::uint64_t>(static_cast<std::uint32_t>(row)) << 32) |
           static_cast<std::uint32_t>(column);
}

}  // namespace

void GlEngine::reset_stroke_resources() {
    m_stroking = false;
    m_planner.reset();
    m_blurred.reset();
    m_blurred_done = {};
    m_pickup_tiles.clear();
}

void GlEngine::capture(RectI area) {
    area = area.intersected(bounds());
    if (area.empty() || m_captured.empty() || !m_source) return;
    const Scoped timed(*m_telemetry, Step::Capture);
    for_each_tile(area, kUndoTileSize, [&](int column, int row) {
        if (!m_captured.set(column, row)) return;
        const RectI tile = m_captured.area(column, row);
        (void)m_source->copy_from(*m_canvas, tile, {tile.x, tile.y});
    });
}

Rgba8 GlEngine::source_pixel(int x, int y) {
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

bool GlEngine::ensure_scratch(gl::GlTexture& source, RectI area) {
    if (!m_scratch || m_scratch->width() < area.width || m_scratch->height() < area.height) {
        const int wide = std::max(area.width, m_scratch ? m_scratch->width() : 0);
        const int high = std::max(area.height, m_scratch ? m_scratch->height() : 0);
        m_scratch = gl::GlTexture::create_uninitialized(*m_context, wide, high);
        if (!m_scratch) return false;
    }
    return m_scratch->copy_from(source, area, {0, 0});
}

void GlEngine::begin_stroke(const BrushParams& params) {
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
        m_captured = TileSet(width(), height(), kUndoTileSize);
    } else {
        m_captured = {};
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

void GlEngine::describe_stroke(Pass& pass) {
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

void GlEngine::bind_stamp_textures(Pass& pass, int stage) {
    // Every sampler reads something, and none reads the picture the pass writes.
    const gl::GlTexture& none = *m_dummy;
    const BrushProfile& profile = m_planner->profile();
    pass.texture("u_clip", 0, m_clipped ? *m_clip_texture : none);
    pass.texture("u_before", 1, m_reads ? *m_scratch : none);
    pass.texture("u_blurred", 2, m_params.brush.kind == BrushKind::Blur && m_blurred ? *m_blurred : none);
    pass.texture("u_laid", 3, stage == 0 && profile.flat && m_laid ? *m_laid : none);
}

RectI GlEngine::paint_stamp(const StampPlan& plan) {
    const RectI area = plan.area;
    if (area.empty()) return {};
    const Scoped timed(*m_telemetry, Step::Stamps);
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

void GlEngine::paint_hard(std::span<const StampPlan> plans) {
    if (plans.empty()) return;
    const Scoped timed(*m_telemetry, Step::Stamps);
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

RectI GlEngine::plan_and_paint(const std::function<RectI(const BrushPlanner::Painter&)>& plan) {
    if (m_reads) return plan([this](const StampPlan& stamp) { return paint_stamp(stamp); });
    std::vector<StampPlan> stamps;
    const RectI area = plan([&](const StampPlan& stamp) {
        stamps.push_back(stamp);
        return stamp.area;
    });
    paint_hard(stamps);
    return area;
}

void GlEngine::ensure_blurred(RectI area) {
    area = area.intersected(bounds());
    if (area.empty()) return;
    if (!m_blurred) {
        m_blurred = gl::GlTexture::create_uninitialized(*m_context, width(), height());
        if (!m_blurred) return;
        m_blurred_done = TileSet(width(), height(), kBlurChunkSize);
    }
    // A quarter of the size: the blur reaches as far as half the brush, which
    // keeps its effect inside the tip the user can see.
    const int radius = std::max(1, m_params.brush.size / 4);
    const gl::GlContext::Scope scope(*m_context);

    for_each_tile(area, kBlurChunkSize, [&](int column, int row) {
        if (!m_blurred_done.set(column, row)) return;

        const RectI chunk = m_blurred_done.area(column, row);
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

RectI GlEngine::stroke_to(Point2f point) {
    if (!m_stroking) return {};
    const Telemetry::Clock::time_point asked = Telemetry::Clock::now();
    const gl::GlContext::Scope scope(*m_context);
    m_telemetry->add(Step::Context, Telemetry::Clock::now() - asked);
    const SourceView view(*this);
    return plan_and_paint(
        [&](const BrushPlanner::Painter& paint) { return m_planner->stroke_to(bounds(), point, view, paint); });
}

RectI GlEngine::stroke_path(std::span<const Point2f> points) {
    if (!m_stroking || points.empty()) return {};
    const Telemetry::Clock::time_point asked = Telemetry::Clock::now();
    const gl::GlContext::Scope scope(*m_context);
    m_telemetry->add(Step::Context, Telemetry::Clock::now() - asked);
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

RectI GlEngine::end_stroke() {
    if (!m_stroking) return {};
    const Scoped timed(*m_telemetry, Step::Finish);
    const gl::GlContext::Scope scope(*m_context);
    const SourceView view(*this);
    const RectI area =
        plan_and_paint([&](const BrushPlanner::Painter& paint) { return m_planner->finish(bounds(), view, paint); });
    if (m_laid) (void)m_laid->clear(m_stroke_area, kTransparent);
    reset_stroke_resources();
    m_stroke_area = {};
    return area;
}

void GlEngine::cancel_stroke() {
    if (!m_stroking) return;
    const gl::GlContext::Scope scope(*m_context);
    if (!m_captured.empty() && m_source) {
        // Puts back the squares the stroke reached, and only those: elsewhere the
        // source holds nothing.
        for_each_tile(m_stroke_area.intersected(bounds()), kUndoTileSize, [&](int column, int row) {
            if (!m_captured.test(column, row)) return;
            const RectI tile = m_captured.area(column, row);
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

RectI GlEngine::stamp(const Dab& dab) {
    begin_stroke(dab.params);
    const RectI area = stroke_to(dab.center).united(end_stroke());
    mark_dirty(area);
    return area;
}

}  // namespace lsp
