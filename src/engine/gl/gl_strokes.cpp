#include "engine/gl/gl_internal.hpp"

namespace lsp {

namespace {

// The widest tip whose edge the card places on exactly the pixels the
// processor does.
constexpr int kMaxHardTipSize = 2048;
// Pixels a side of the squares of the stroke's source that a tip picking up
// colour reads at a time.
constexpr int kPickupTileSize = 64;

}  // namespace

void GlEngine::reset_stroke_resources() {
    m_stroking = false;
    m_planner.reset();
    for (auto& [key, tile] : m_source_tiles) release_texture(tile);
    m_source_tiles.clear();
    m_captured = {};
    for (auto& [key, tile] : m_laid_tiles) release_texture(tile);
    m_laid_tiles.clear();
    m_laid_done = {};
    release_texture(m_scratch);
    release_texture(m_blur_a);
    release_texture(m_blur_b);
    for (auto& [key, tile] : m_blurred_tiles) release_texture(tile);
    m_blurred_tiles.clear();
    m_blurred_done = {};
    m_pickup_tiles.clear();
}

void GlEngine::capture(RectI area) {
    area = area.intersected(bounds());
    if (area.empty() || m_captured.empty()) return;
    const Scoped timed(*m_telemetry, Step::Capture);
    for_each_tile(area, kUndoTileSize, [&](int column, int row) {
        if (!m_captured.set(column, row)) return;
        const RectI tile = m_captured.area(column, row);
        std::unique_ptr<gl::GlTexture> tex = acquire_texture(tile.width, tile.height, true);
        if (!tex || !tex->copy_from(*m_canvas, tile, {0, 0})) {
            release_texture(tex);
            m_captured.unset(column, row);
            return;
        }
        m_source_tiles.emplace(tile_key(column, row), std::move(tex));
    });
}

Rgba8 GlEngine::source_pixel(int x, int y) {
    if (!bounds().contains(x, y)) return kTransparent;
    const int column = x / kPickupTileSize;
    const int row = y / kPickupTileSize;
    const RectI area = RectI{column * kPickupTileSize, row * kPickupTileSize, kPickupTileSize, kPickupTileSize}
                           .intersected(bounds());
    auto found = m_pickup_tiles.find(tile_key(column, row));
    if (found == m_pickup_tiles.end()) {
        capture(area);
        const int src_col = x / kUndoTileSize;
        const int src_row = y / kUndoTileSize;
        const auto src_it = m_source_tiles.find(tile_key(src_col, src_row));
        if (src_it == m_source_tiles.end() || !src_it->second) return kTransparent;
        const RectI src_area = m_captured.area(src_col, src_row);
        const RectI local{area.x - src_area.x, area.y - src_area.y, area.width, area.height};
        found = m_pickup_tiles.emplace(tile_key(column, row), src_it->second->read(local)).first;
    }
    const PixelBuffer& tile = found->second;
    if (!tile.contains(x - area.x, y - area.y)) return kTransparent;
    return tile.at(x - area.x, y - area.y);
}

bool GlEngine::ensure_scratch(gl::GlTexture& source, RectI area) {
    if (!m_scratch || m_scratch->width() < area.width || m_scratch->height() < area.height) {
        const int wide = std::max(area.width, m_scratch ? m_scratch->width() : 0);
        const int high = std::max(area.height, m_scratch ? m_scratch->height() : 0);
        release_texture(m_scratch);
        m_scratch = acquire_texture(wide, high, false);
        if (!m_scratch) return false;
    }
    return m_scratch->copy_from(source, area, {0, 0});
}

gl::GlTexture* GlEngine::ensure_laid_tile(int column, int row, RectI* chunk) {
    if (m_laid_done.empty()) m_laid_done = TileSet(width(), height(), kCoverageChunkSize);
    const RectI area = m_laid_done.area(column, row);
    if (chunk != nullptr) *chunk = area;
    if (area.empty()) return nullptr;
    const std::uint64_t key = tile_key(column, row);
    if (const auto found = m_laid_tiles.find(key); found != m_laid_tiles.end()) return found->second.get();
    std::unique_ptr<gl::GlTexture> tile =
        acquire_cleared_texture(area.width, area.height, kTransparent, true, gl::GlTexture::Format::R8);
    if (!tile) return nullptr;
    gl::GlTexture* raw = tile.get();
    m_laid_tiles.emplace(key, std::move(tile));
    return raw;
}

void GlEngine::begin_stroke(const BrushParams& params) {
    const gl::GlContext::Scope scope(*m_context);
    cancel_stroke();
    m_params = params;
    m_stroke_area = {};
    if (!load_clip(params.clip)) return;
    m_planner.emplace(params.brush, params.color);
    m_stroke_described = false;
    const BrushProfile& profile = m_planner->profile();
    const bool needs_source = !m_recording || params.brush.kind == BrushKind::Blur || profile.pickup > 0.0f;
    m_captured = needs_source ? TileSet(width(), height(), kUndoTileSize) : TileSet{};
    // A tip whose stamps put the colour on whole needs nothing of what is under it,
    // unless what is under it decides where they land.
    m_reads = params.erase || params.only_over ||
              !(params.brush.kind == BrushKind::Brush && profile.alpha >= 1.0f && !profile.flat &&
                std::max(1, params.brush.size) <= kMaxHardTipSize);
    m_stroking = true;
}

void GlEngine::describe_brush(Pass& pass, const Brush& brush, const BrushProfile& profile, bool reads,
                              bool erase, std::optional<Rgba8> only_over) const {
    const Rgba8 limit = only_over.value_or(kTransparent);
    pass.i1("u_limited", only_over ? 1 : 0);
    pass.i4("u_only_over", limit.r, limit.g, limit.b, limit.a);
    pass.i1("u_kind", brush.kind == BrushKind::Blur ? 1 : brush.kind == BrushKind::Liquify ? 2 : 0);
    pass.i1("u_hard", reads ? 0 : 1);
    pass.i1("u_reads", reads ? 1 : 0);
    pass.i1("u_clipped", m_clipped ? 1 : 0);
    pass.i1("u_shape", profile.shape == BrushShape::Square ? 1 : 0);
    pass.i1("u_deposit", static_cast<int>(profile.deposit));
    pass.i1("u_follows", profile.follows_stroke ? 1 : 0);
    pass.i1("u_flat", profile.flat ? 1 : 0);
    pass.i1("u_blend", erase ? 2 : profile.blend == BlendMode::Multiply ? 1 : 0);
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

void GlEngine::describe_stroke(Pass& pass) {
    describe_brush(pass, m_params.brush, m_planner->profile(), m_reads, m_params.erase, m_params.only_over);
}

void GlEngine::bind_stamp_inputs(Pass& pass, int stage, const BrushProfile& profile, bool reads,
                                 const gl::GlTexture* before, const gl::GlTexture* blurred,
                                 const gl::GlTexture* laid, Point2i laid_origin) {
    // Every sampler reads something, and none reads the picture the pass writes.
    const gl::GlTexture& none = *m_dummy;
    const bool use_clip = m_clipped && m_clip_texture != nullptr;
    pass.texture("u_clip", 0, use_clip ? *m_clip_texture : none);
    pass.i2("u_clip_origin", use_clip ? m_clip_area.x : 0, use_clip ? m_clip_area.y : 0);
    pass.i2("u_clip_size", use_clip ? m_clip_area.width : 0, use_clip ? m_clip_area.height : 0);
    pass.texture("u_before", 1, reads && before != nullptr ? *before : none);
    pass.texture("u_blurred", 2, blurred != nullptr ? *blurred : none);
    pass.texture("u_laid", 3, stage == 0 && profile.flat && laid != nullptr ? *laid : none);
    pass.i2("u_laid_origin", laid_origin.x, laid_origin.y);
}

void GlEngine::bind_stamp_textures(Pass& pass, int stage, const gl::GlTexture* blurred, const gl::GlTexture* laid,
                                   Point2i laid_origin) {
    const gl::GlTexture* blur_tex = m_params.brush.kind == BrushKind::Blur ? blurred : nullptr;
    bind_stamp_inputs(pass, stage, m_planner->profile(), m_reads, m_scratch.get(), blur_tex, laid, laid_origin);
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
    const auto describe = [&](Pass& pass, int stage, Point2i target_origin, const gl::GlTexture* blurred,
                              Point2i blurred_origin, const gl::GlTexture* laid, Point2i laid_origin) {
        if (!m_stroke_described) describe_stroke(pass);
        pass.i1("u_pass", stage);
        pass.i1("u_instanced", 0);
        pass.i2("u_target_origin", target_origin.x, target_origin.y);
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
        pass.i2("u_blurred_origin", blurred_origin.x, blurred_origin.y);
        bind_stamp_textures(pass, stage, blurred, laid, laid_origin);
    };

    record(area);
    const auto draw_blur_sub = [&](RectI target_rect, const gl::GlTexture* laid, Point2i laid_origin) {
        for_each_tile(target_rect, kBlurChunkSize, [&](int bcol, int brow) {
            const auto found = m_blurred_tiles.find(tile_key(bcol, brow));
            if (found == m_blurred_tiles.end() || !found->second) return;
            const RectI bchunk = m_blurred_done.area(bcol, brow);
            const RectI sub = target_rect.intersected(bchunk);
            if (sub.empty()) return;
            Pass pass(*m_context, *m_programs->stamp, *m_canvas);
            if (!pass.ok()) return;
            describe(pass, 0, {0, 0}, found->second.get(), {bchunk.x, bchunk.y}, laid, laid_origin);
            m_stroke_described = true;
            pass.draw(sub);
        });
    };

    if (profile.flat) {
        for_each_tile(area, kCoverageChunkSize, [&](int column, int row) {
            RectI chunk;
            gl::GlTexture* laid_tile = ensure_laid_tile(column, row, &chunk);
            if (laid_tile == nullptr) return;
            const RectI sub = area.intersected(chunk);
            if (sub.empty()) return;
            if (blur) {
                draw_blur_sub(sub, laid_tile, {chunk.x, chunk.y});
            } else {
                Pass pass(*m_context, *m_programs->stamp, *m_canvas);
                if (!pass.ok()) return;
                describe(pass, 0, {0, 0}, nullptr, {0, 0}, laid_tile, {chunk.x, chunk.y});
                m_stroke_described = true;
                pass.draw(sub);
            }
            // Records the ink now on the tile so the next stamp adds only what goes beyond it.
            Pass pass(*m_context, *m_programs->stamp, *laid_tile);
            if (pass.ok()) {
                api.Enable(gl::kBlend);
                api.BlendEquation(gl::kMax);
                describe(pass, 1, {chunk.x, chunk.y}, nullptr, {0, 0}, nullptr, {0, 0});
                pass.draw(sub);
                api.BlendEquation(gl::kFuncAdd);
                api.Disable(gl::kBlend);
            }
        });
    } else if (blur) {
        draw_blur_sub(area, nullptr, {0, 0});
    } else {
        Pass pass(*m_context, *m_programs->stamp, *m_canvas);
        if (!pass.ok()) return {};
        describe(pass, 0, {0, 0}, nullptr, {0, 0}, nullptr, {0, 0});
        m_stroke_described = true;
        pass.draw(area);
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
        const std::size_t stride = count * 4;
        m_scratch_ints.resize(stride * 2);
        std::size_t written = 0;
        for (const StampPlan& plan : plans.subspan(first, count)) {
            if (plan.area.empty()) continue;
            const std::size_t offset = written * 4;
            m_scratch_ints[offset + 0] = plan.area.x;
            m_scratch_ints[offset + 1] = plan.area.y;
            m_scratch_ints[offset + 2] = plan.area.width;
            m_scratch_ints[offset + 3] = plan.area.height;
            m_scratch_ints[stride + offset + 0] = round_to_int(plan.cx * 2.0f);
            m_scratch_ints[stride + offset + 1] = round_to_int(plan.cy * 2.0f);
            m_scratch_ints[stride + offset + 2] = 0;
            m_scratch_ints[stride + offset + 3] = 0;
            ++written;
            m_stroke_area = m_stroke_area.united(plan.area);
            mark_dirty(plan.area);
        }
        if (written == 0) continue;

        Pass pass(*m_context, *m_programs->stamp, *m_canvas);
        if (!pass.ok()) return;
        if (!m_stroke_described) describe_stroke(pass);
        m_stroke_described = true;
        const StampPlan& any = plans[first];
        pass.i1("u_pass", 0);
        pass.i1("u_instanced", 1);
        pass.i2("u_target_origin", 0, 0);
        pass.f4("u_paint", static_cast<float>(any.paint.r), static_cast<float>(any.paint.g),
                static_cast<float>(any.paint.b), static_cast<float>(any.paint.a));
        pass.i2("u_before_origin", 0, 0);
        pass.i2("u_before_size", 1, 1);
        pass.i2("u_blurred_origin", 0, 0);
        m_context->api().Uniform4iv(m_programs->stamp->uniform("u_areas"), static_cast<gl::SizeI>(written),
                                    m_scratch_ints.data());
        m_context->api().Uniform4iv(m_programs->stamp->uniform("u_centers"), static_cast<gl::SizeI>(written),
                                    m_scratch_ints.data() + stride);
        bind_stamp_textures(pass, 0);
        pass.draw_instances(static_cast<int>(written));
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
    if (m_blurred_done.empty()) m_blurred_done = TileSet(width(), height(), kBlurChunkSize);
    // A quarter of the size: the blur reaches as far as half the brush, which
    // keeps its effect inside the tip the user can see.
    const int radius = std::max(1, m_params.brush.size / 4);
    const gl::GlContext::Scope scope(*m_context);

    for_each_tile(area, kBlurChunkSize, [&](int column, int row) {
        if (!m_blurred_done.set(column, row)) return;

        const RectI chunk = m_blurred_done.area(column, row);
        if (chunk.empty()) return;
        // Each of the four passes lets edge effects creep radius pixels
        // inwards, so a margin of twice the radius keeps them out of the chunk.
        const int margin = 2 * radius;
        const RectI window =
            RectI{chunk.x - margin, chunk.y - margin, chunk.width + 2 * margin, chunk.height + 2 * margin}
                .intersected(bounds());
        capture(window);
        const auto room = [&](std::unique_ptr<gl::GlTexture>& texture) {
            if (texture && texture->width() >= window.width && texture->height() >= window.height) return true;
            const int wide = std::max(window.width, texture ? texture->width() : 0);
            const int high = std::max(window.height, texture ? texture->height() : 0);
            release_texture(texture);
            texture = acquire_texture(wide, high, false);
            return texture != nullptr;
        };
        std::unique_ptr<gl::GlTexture> tile = acquire_texture(chunk.width, chunk.height, true);
        if (!tile || !room(m_blur_a) || !room(m_blur_b)) {
            release_texture(tile);
            m_blurred_done.unset(column, row);
            return;
        }

        bool copied_all = true;
        for_each_tile(window, kUndoTileSize, [&](int src_col, int src_row) {
            if (!copied_all) return;
            const auto src_it = m_source_tiles.find(tile_key(src_col, src_row));
            if (src_it == m_source_tiles.end() || !src_it->second) {
                copied_all = false;
                return;
            }
            const RectI src_area = m_captured.area(src_col, src_row);
            const RectI hit = window.intersected(src_area);
            if (hit.empty()) return;
            const RectI local_from{hit.x - src_area.x, hit.y - src_area.y, hit.width, hit.height};
            if (!m_blur_b->copy_from(*src_it->second, local_from, {hit.x - window.x, hit.y - window.y}))
                copied_all = false;
        });
        if (!copied_all) {
            release_texture(tile);
            m_blurred_done.unset(column, row);
            return;
        }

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
        run(*m_blur_a, whole, *m_blur_b, {0, 0}, {0, 0}, {1, 0}, true, false);
        run(*m_blur_b, whole, *m_blur_a, {0, 0}, {0, 0}, {0, 1}, false, false);
        run(*m_blur_a, whole, *m_blur_b, {0, 0}, {0, 0}, {1, 0}, false, false);
        run(*tile, {0, 0, chunk.width, chunk.height}, *m_blur_a, {0, 0}, {window.x - chunk.x, window.y - chunk.y},
            {0, 1}, false, true);
        m_blurred_tiles.emplace(tile_key(column, row), std::move(tile));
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
    reset_stroke_resources();
    m_stroke_area = {};
    return area;
}

void GlEngine::cancel_stroke() {
    if (!m_stroking) return;
    const gl::GlContext::Scope scope(*m_context);
    if (!m_captured.empty() && !m_source_tiles.empty()) {
        // Puts back the squares the stroke reached, and only those.
        for_each_tile(m_stroke_area.intersected(bounds()), kUndoTileSize, [&](int column, int row) {
            if (!m_captured.test(column, row)) return;
            const auto found = m_source_tiles.find(tile_key(column, row));
            if (found == m_source_tiles.end() || !found->second) return;
            const RectI tile = m_captured.area(column, row);
            (void)m_canvas->copy_from(*found->second, {0, 0, tile.width, tile.height}, {tile.x, tile.y});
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
    mark_dirty(m_stroke_area);
    reset_stroke_resources();
    m_stroke_area = {};
}

RectI GlEngine::stamp(const Dab& dab) {
    const gl::GlContext::Scope scope(*m_context);
    begin_stroke(dab.params);
    const RectI area = stroke_to(dab.center).united(end_stroke());
    mark_dirty(area);
    return area;
}

}  // namespace lsp
