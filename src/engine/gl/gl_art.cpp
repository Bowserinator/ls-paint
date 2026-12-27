#include "engine/gl/gl_internal.hpp"

#include <numbers>

namespace lsp {

namespace {

constexpr std::size_t kRectInts = 4;
constexpr int kArtMaxHardTipSize = 2048;
constexpr int kArtPickupTileSize = 64;

RectI art_region(const ShapeArt& art, RectI canvas) {
    RectI region;
    for (const PatternLayer& pattern : art.patterns) {
        for (const RectI& rect : pattern.rects) region = region.united(rect.intersected(canvas));
    }
    for (const FlatLayer& layer : art.layers) {
        for (const RectI& rect : layer.rects) region = region.united(rect.intersected(canvas));
    }
    if (art.repair && !region.empty()) region = region.united(art.repair->intersected(canvas));
    for (const StrokeLayer& stroke : art.strokes) {
        if (stroke.points.size() < 2) continue;
        const int reach = 2 * std::max(1, stroke.thickness) + 2;
        region = region.united(raster::bounds_points(stroke.points, stroke.thickness).grown(reach).intersected(canvas));
    }
    return region;
}

bool repairs_gaps(const ShapeArt& art) {
    return art.repair.has_value() && art.layers.size() >= 2;
}

RectI hatch_box(std::span<const RectI> rects, RectI canvas, const SelectionMask* clip) {
    RectI box;
    const bool has_clip = clip != nullptr && clip->active() && !clip->empty();
    const RectI clip_bounds = has_clip ? clip->bounds().intersected(canvas) : RectI{};
    if (has_clip && clip_bounds.empty()) return {};
    for (const RectI& raw : rects) {
        const RectI rect = raw.intersected(canvas);
        if (rect.empty()) continue;
        if (!has_clip) {
            box = box.united(rect);
            continue;
        }
        const RectI hit = rect.intersected(clip_bounds);
        if (hit.empty()) continue;
        for (int y = hit.y; y < hit.bottom(); ++y) {
            clip->row(y).for_each_run(hit.x, hit.right(), [&](int begin, int end) {
                box = box.united({begin, y, end - begin, 1});
            });
        }
    }
    return box;
}

class TexturePickupSource final : public PickupSource {
public:
    TexturePickupSource(const gl::GlTexture& target, Point2i origin, bool blank)
        : m_target(target),
          m_origin(origin),
          m_extent(origin.x, origin.y, target.width(), target.height()),
          m_blank(blank) {}

    [[nodiscard]] bool contains(int x, int y) const override { return m_extent.contains(x, y); }

    [[nodiscard]] Rgba8 at(int x, int y) const override {
        if (m_blank || !m_extent.contains(x, y)) return kTransparent;
        const int col = (x - m_origin.x) / kArtPickupTileSize;
        const int row = (y - m_origin.y) / kArtPickupTileSize;
        const std::uint64_t key = tile_key(col, row);
        auto it = m_tiles.find(key);
        if (it == m_tiles.end()) {
            const RectI local =
                RectI{col * kArtPickupTileSize, row * kArtPickupTileSize, kArtPickupTileSize, kArtPickupTileSize}
                    .intersected(m_target.bounds());
            it = m_tiles.emplace(key, m_target.read(local)).first;
        }
        const int lx = (x - m_origin.x) - col * kArtPickupTileSize;
        const int ly = (y - m_origin.y) - row * kArtPickupTileSize;
        return it->second.contains(lx, ly) ? it->second.at(lx, ly) : kTransparent;
    }

private:
    const gl::GlTexture& m_target;
    Point2i m_origin;
    RectI m_extent;
    bool m_blank = false;
    mutable std::unordered_map<std::uint64_t, PixelBuffer> m_tiles;
};

}  // namespace

bool GlEngine::can_paint_art(const ShapeArt& art) const noexcept {
    if (!m_programs) return false;
    if (!art.layers.empty() && !m_programs->art_rect) return false;
    if (!art.patterns.empty() && (!m_programs->art_rect || !m_programs->art_pattern)) return false;
    if (!art.strokes.empty() && !m_programs->stamp) return false;
    return !repairs_gaps(art) || (m_programs->art_repair && m_programs->art_compose);
}

bool GlEngine::blend_art(const gl::GlTexture& layer, RectI region, float opacity) {
    std::unique_ptr<gl::GlTexture> before = acquire_texture(region.width, region.height, true);
    if (!before || !before->copy_from(*m_canvas, region, {0, 0})) {
        release_texture(before);
        return false;
    }
    bool ok = false;
    {
        Pass pass(*m_context, *m_programs->art_blend, *m_canvas);
        if (pass.ok()) {
            pass.texture("u_layer", 0, layer);
            pass.texture("u_before", 1, *before);
            pass.i2("u_origin", region.x, region.y);
            pass.f1("u_opacity", opacity);
            pass.draw(region);
            ok = true;
        }
    }
    release_texture(before);
    return ok;
}

bool GlEngine::draw_art_rects(gl::GlTexture& target, Point2i origin, Rgba8 color, std::span<const RectI> rects,
                              bool* drew) {
    const RectI extent{origin.x, origin.y, target.width(), target.height()};
    const gl::Api& api = m_context->api();
    const bool use_clip = m_clipped && m_clip_texture != nullptr;

    m_scratch_ints.clear();
    m_scratch_ints.reserve(rects.size() * kRectInts);
    for (const RectI& raw : rects) {
        const RectI rect = raw.intersected(extent);
        if (!rect.empty()) m_scratch_ints.insert(m_scratch_ints.end(), {rect.x, rect.y, rect.width, rect.height});
    }
    if (m_scratch_ints.empty()) return true;

    Pass pass(*m_context, *m_programs->art_rect, target);
    if (!pass.ok()) return false;
    pass.f4("u_color", static_cast<float>(color.r), static_cast<float>(color.g), static_cast<float>(color.b),
            static_cast<float>(color.a));
    pass.i2("u_origin", origin.x, origin.y);
    pass.i1("u_clipped", m_clipped ? 1 : 0);
    pass.i2("u_clip_origin", use_clip ? m_clip_area.x : 0, use_clip ? m_clip_area.y : 0);
    pass.i2("u_clip_size", use_clip ? m_clip_area.width : 0, use_clip ? m_clip_area.height : 0);
    pass.texture("u_clip", 0, use_clip ? *m_clip_texture : *m_dummy);
    const std::size_t total = m_scratch_ints.size() / kRectInts;
    for (std::size_t first = 0; first < total; first += gl_shaders::kArtBatch) {
        const std::size_t count = std::min<std::size_t>(gl_shaders::kArtBatch, total - first);
        api.Uniform4iv(m_programs->art_rect->uniform("u_rects"), static_cast<gl::SizeI>(count),
                       m_scratch_ints.data() + first * kRectInts);
        pass.draw_instances(static_cast<int>(count));
        if (drew != nullptr) *drew = true;
    }
    return true;
}

bool GlEngine::draw_art_patterns(gl::GlTexture& target, Point2i origin, const ShapeArt& art,
                                 const SelectionMask* clip, bool target_blank, bool* drew) {
    const RectI extent{origin.x, origin.y, target.width(), target.height()};
    const RectI canvas = bounds();
    for (const PatternLayer& pattern : art.patterns) {
        if (pattern.rects.empty() || pattern.color.a == 0) continue;
        const RectI box = hatch_box(pattern.rects, canvas, clip);
        if (box.empty()) continue;
        const RectI draw_area = box.intersected(extent);
        if (draw_area.empty()) continue;

        std::unique_ptr<gl::GlTexture> mask =
            acquire_cleared_texture(draw_area.width, draw_area.height, kTransparent, true, gl::GlTexture::Format::R8);
        std::unique_ptr<gl::GlTexture> before;
        struct PatternPoolGuard {
            const GlEngine& engine;
            std::unique_ptr<gl::GlTexture>& mask;
            std::unique_ptr<gl::GlTexture>& before;
            ~PatternPoolGuard() {
                engine.release_texture(mask);
                engine.release_texture(before);
            }
        } pool_guard{*this, mask, before};
        (void)pool_guard;
        if (!mask) return false;

        const RectI local_area{draw_area.x - origin.x, draw_area.y - origin.y, draw_area.width, draw_area.height};
        if (!target_blank) {
            before = acquire_texture(draw_area.width, draw_area.height, true);
            if (!before || !before->copy_from(target, local_area, {0, 0})) return false;
        }
        if (!draw_art_rects(*mask, {draw_area.x, draw_area.y}, kWhite, pattern.rects)) return false;

        const int thickness = std::max(1, pattern.thickness);
        const Brush brush{thickness, kDefaultBrushSpacing, BrushShape::Round, pattern.kind};
        const BrushProfile profile = BrushPlanner::effective_profile(brush);
        const float gap = pattern.kind == BrushKind::Crayon
                              ? std::max(kCrayonHatchMinGap, static_cast<float>(thickness))
                              : std::max(1.0f, static_cast<float>(thickness) * kTouchingHatchGapRatio);
        float line_step = gap * std::numbers::sqrt2_v<float>;
        const float height = static_cast<float>(box.height);
        const float lines = (static_cast<float>(box.width) + height) / line_step;
        const float work = lines * height * std::numbers::sqrt2_v<float>;
        if (work > kHatchWorkBudget) line_step *= work / kHatchWorkBudget;
        const float stamp_step = std::max(1.0f, profile.spacing * static_cast<float>(thickness));

        Pass pass(*m_context, *m_programs->art_pattern, target);
        if (!pass.ok()) return false;
        pass.i1("u_shape", profile.shape == BrushShape::Square ? 1 : 0);
        pass.i1("u_deposit", static_cast<int>(profile.deposit));
        pass.i1("u_follows", profile.follows_stroke ? 1 : 0);
        pass.i1("u_blend", profile.blend == BlendMode::Multiply ? 1 : 0);
        pass.f1("u_feather", profile.feather);
        pass.f1("u_coverage", profile.coverage);
        pass.f1("u_alpha", profile.alpha);
        pass.f1("u_grain", profile.grain);
        pass.f1("u_bristle", profile.bristle);
        pass.f1("u_ragged", profile.ragged);
        pass.f1("u_tint", profile.tint);
        pass.f1("u_wet_edge", profile.wet_edge);
        pass.i1("u_size", thickness);
        pass.f1("u_nib", profile.nib_width);
        pass.f1("u_stamp_step", stamp_step);
        pass.f1("u_line_step", line_step);
        pass.f1("u_first_x", first_hatch_x(box, line_step));
        pass.i4("u_box", box.x, box.y, box.width, box.height);
        pass.f4("u_paint", static_cast<float>(pattern.color.r), static_cast<float>(pattern.color.g),
                static_cast<float>(pattern.color.b), static_cast<float>(pattern.color.a));
        pass.i2("u_origin", origin.x, origin.y);
        pass.i2("u_mask_origin", draw_area.x, draw_area.y);
        pass.i2("u_mask_size", draw_area.width, draw_area.height);
        pass.i1("u_has_before", target_blank ? 0 : 1);
        pass.texture("u_mask", 0, *mask);
        pass.texture("u_before", 1, target_blank ? *m_dummy : *before);
        pass.draw(local_area);
        if (drew != nullptr) *drew = true;
    }
    return true;
}

bool GlEngine::draw_art_layers(gl::GlTexture& target, Point2i origin, const ShapeArt& art, bool* drew) {
    for (const FlatLayer& layer : art.layers) {
        if (!draw_art_rects(target, origin, layer.color, layer.rects, drew)) return false;
    }
    return true;
}

bool GlEngine::draw_art_strokes(gl::GlTexture& target, Point2i origin, const ShapeArt& art, bool target_blank,
                                bool* drew) {
    if (art.strokes.empty()) return true;
    const RectI extent{origin.x, origin.y, target.width(), target.height()};
    const gl::Api& api = m_context->api();
    const bool has_prior = !target_blank || !art.patterns.empty() || !art.layers.empty();
    const TexturePickupSource pickup(target, origin, !has_prior);

    for (const StrokeLayer& stroke : art.strokes) {
        if (stroke.points.size() < 2) continue;
        const int thickness = std::max(1, stroke.thickness);
        const Brush brush{thickness, kDefaultBrushSpacing, BrushShape::Round, stroke.kind};
        BrushPlanner planner(brush, stroke.color);
        const BrushProfile& profile = planner.profile();
        const bool reads =
            !(brush.kind == BrushKind::Brush && profile.alpha >= 1.0f && !profile.flat && thickness <= kArtMaxHardTipSize);

        std::unique_ptr<gl::GlTexture> scratch;
        TileSet laid_done(target.width(), target.height(), kCoverageChunkSize);
        std::unordered_map<std::uint64_t, std::unique_ptr<gl::GlTexture>> laid_tiles;
        struct StrokePoolGuard {
            const GlEngine& engine;
            std::unique_ptr<gl::GlTexture>& scratch;
            std::unordered_map<std::uint64_t, std::unique_ptr<gl::GlTexture>>& laid_tiles;
            ~StrokePoolGuard() {
                engine.release_texture(scratch);
                for (auto& [key, tile] : laid_tiles) engine.release_texture(tile);
            }
        } pool_guard{*this, scratch, laid_tiles};
        (void)pool_guard;

        bool described = false;
        bool ok = true;

        const auto ensure_stroke_scratch = [&](RectI local_area) {
            if (!scratch || scratch->width() < local_area.width || scratch->height() < local_area.height) {
                const int wide = std::max(local_area.width, scratch ? scratch->width() : 0);
                const int high = std::max(local_area.height, scratch ? scratch->height() : 0);
                release_texture(scratch);
                scratch = acquire_texture(wide, high, false);
                if (!scratch) return false;
            }
            return scratch->copy_from(target, local_area, {0, 0});
        };

        const auto ensure_stroke_laid = [&](int column, int row, RectI* chunk) -> gl::GlTexture* {
            const RectI area = laid_done.area(column, row);
            if (chunk != nullptr) *chunk = area;
            if (area.empty()) return nullptr;
            const std::uint64_t key = tile_key(column, row);
            if (const auto found = laid_tiles.find(key); found != laid_tiles.end()) return found->second.get();
            std::unique_ptr<gl::GlTexture> tile =
                acquire_cleared_texture(area.width, area.height, kTransparent, true, gl::GlTexture::Format::R8);
            if (!tile) return nullptr;
            gl::GlTexture* raw = tile.get();
            laid_tiles.emplace(key, std::move(tile));
            return raw;
        };

        const auto setup_pass = [&](Pass& pass, const StampPlan& plan, int stage, Point2i target_origin, RectI under,
                                    const gl::GlTexture* laid, Point2i laid_origin) {
            if (!described) {
                describe_brush(pass, brush, profile, reads, false);
                described = true;
            }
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
            pass.i2("u_blurred_origin", 0, 0);
            bind_stamp_inputs(pass, stage, profile, reads, scratch.get(), nullptr, laid, laid_origin);
        };

        const auto paint_stamp = [&](const StampPlan& plan) -> RectI {
            if (!ok) return {};
            const RectI area = plan.area.intersected(extent);
            if (area.empty()) return {};
            const RectI local_area{area.x - origin.x, area.y - origin.y, area.width, area.height};
            if (reads && !ensure_stroke_scratch(local_area)) {
                ok = false;
                return {};
            }

            if (profile.flat) {
                for_each_tile(local_area, kCoverageChunkSize, [&](int column, int row) {
                    if (!ok) return;
                    RectI chunk;
                    gl::GlTexture* laid_tile = ensure_stroke_laid(column, row, &chunk);
                    if (laid_tile == nullptr) {
                        ok = false;
                        return;
                    }
                    const RectI sub_local = local_area.intersected(chunk);
                    if (sub_local.empty()) return;
                    const RectI sub{sub_local.x + origin.x, sub_local.y + origin.y, sub_local.width, sub_local.height};
                    const Point2i laid_origin{origin.x + chunk.x, origin.y + chunk.y};
                    {
                        Pass pass(*m_context, *m_programs->stamp, target);
                        if (!pass.ok()) {
                            ok = false;
                            return;
                        }
                        setup_pass(pass, plan, 0, origin, area, laid_tile, laid_origin);
                        pass.draw(sub);
                        if (drew != nullptr) *drew = true;
                    }
                    Pass pass(*m_context, *m_programs->stamp, *laid_tile);
                    if (!pass.ok()) {
                        ok = false;
                        return;
                    }
                    api.Enable(gl::kBlend);
                    api.BlendEquation(gl::kMax);
                    setup_pass(pass, plan, 1, laid_origin, area, nullptr, {0, 0});
                    pass.draw(sub);
                    api.BlendEquation(gl::kFuncAdd);
                    api.Disable(gl::kBlend);
                });
            } else {
                Pass pass(*m_context, *m_programs->stamp, target);
                if (!pass.ok()) {
                    ok = false;
                    return {};
                }
                setup_pass(pass, plan, 0, origin, area, nullptr, {0, 0});
                pass.draw(area);
                if (drew != nullptr) *drew = true;
            }
            return ok ? area : RectI{};
        };

        for (const Point2f& point : stroke.points) {
            if (!ok) break;
            (void)planner.stroke_to(extent, point, pickup, paint_stamp);
        }
        if (ok && stroke.closed) (void)planner.stroke_to(extent, stroke.points.front(), pickup, paint_stamp);
        if (ok) (void)planner.finish(extent, pickup, paint_stamp);
        if (!ok) return false;
    }
    return true;
}

bool GlEngine::draw_art(gl::GlTexture& target, Point2i origin, const ShapeArt& art, const SelectionMask* clip,
                        bool target_blank, bool* drew) {
    if (!draw_art_patterns(target, origin, art, clip, target_blank, drew)) return false;
    if (!draw_art_layers(target, origin, art, drew)) return false;
    return draw_art_strokes(target, origin, art, target_blank, drew);
}

bool GlEngine::repair_art(const gl::GlTexture& layer, gl::GlTexture& repaired, Point2i origin, const ShapeArt& art) {
    const RectI extent{origin.x, origin.y, layer.width(), layer.height()};
    const RectI area = art.repair->intersected(extent);
    Pass pass(*m_context, *m_programs->art_repair, repaired);
    if (!pass.ok()) return false;
    const Rgba8 fill = art.layers[0].color;
    const Rgba8 outline = art.layers[1].color;
    const bool use_clip = m_clipped && m_clip_texture != nullptr;
    pass.texture("u_layer", 0, layer);
    pass.texture("u_clip", 1, use_clip ? *m_clip_texture : *m_dummy);
    pass.i1("u_clipped", m_clipped ? 1 : 0);
    pass.i2("u_origin", origin.x, origin.y);
    pass.i2("u_clip_origin", use_clip ? m_clip_area.x : 0, use_clip ? m_clip_area.y : 0);
    pass.i2("u_clip_size", use_clip ? m_clip_area.width : 0, use_clip ? m_clip_area.height : 0);
    pass.i4("u_area", area.x - origin.x, area.y - origin.y, std::max(area.width, 0), std::max(area.height, 0));
    pass.i4("u_fill", fill.r, fill.g, fill.b, fill.a);
    pass.i4("u_outline", outline.r, outline.g, outline.b, outline.a);
    pass.i1("u_reach", kGapRepairReach);
    pass.draw({0, 0, repaired.width(), repaired.height()});
    return true;
}

std::optional<RectI> GlEngine::paint_art(const ShapeArt& art, const SelectionMask* clip) {
    if (m_stroking || !can_paint_art(art)) return std::nullopt;
    const gl::GlContext::Scope scope(*m_context);
    if (!scope.ok()) return std::nullopt;
    const RectI region = art_region(art, bounds());
    if (region.empty()) return RectI{};
    if (!load_clip(clip)) return std::nullopt;

    const bool translucent = art.opacity < 1.0f;
    if (translucent && !m_programs->art_blend) return std::nullopt;
    const bool repairs = repairs_gaps(art);
    std::unique_ptr<gl::GlTexture> drawn;
    std::unique_ptr<gl::GlTexture> repaired;
    struct ArtPoolGuard {
        const GlEngine& engine;
        std::unique_ptr<gl::GlTexture>& drawn;
        std::unique_ptr<gl::GlTexture>& repaired;
        ~ArtPoolGuard() {
            engine.release_texture(drawn);
            engine.release_texture(repaired);
        }
    } pool_guard{*this, drawn, repaired};
    (void)pool_guard;
    if (repairs || translucent) {
        drawn = acquire_cleared_texture(region.width, region.height, kTransparent, true);
        if (!drawn) return std::nullopt;
    }
    if (repairs) {
        repaired = acquire_texture(region.width, region.height, true);
        if (!repaired) return std::nullopt;
    }

    if (m_recording) {
        const int reach = repairs ? kGapRepairReach : 0;
        std::vector<RectI> areas;
        for (const PatternLayer& pattern : art.patterns) {
            for (const RectI& rect : pattern.rects) areas.push_back(rect);
        }
        for (const FlatLayer& layer : art.layers) {
            for (const RectI& rect : layer.rects) areas.push_back(rect.grown(reach));
        }
        for (const StrokeLayer& stroke : art.strokes) {
            if (stroke.points.size() < 2) continue;
            const int stroke_reach = 2 * std::max(1, stroke.thickness) + 2;
            const RectI area = raster::bounds_points(stroke.points, stroke.thickness).grown(stroke_reach);
            if (!area.empty()) areas.push_back(area);
        }
        record_regions(areas);
    }

    if (!repairs && !translucent) {
        bool drew = false;
        // Once the canvas is touched it counts as painted, so undo still works.
        if (!draw_art(*m_canvas, {0, 0}, art, clip, false, &drew) && !drew) return std::nullopt;
    } else {
        const Point2i origin{region.x, region.y};
        if (!draw_art(*drawn, origin, art, clip, true)) return std::nullopt;
        if (repairs && !repair_art(*drawn, *repaired, origin, art)) return std::nullopt;
        const gl::GlTexture& layer = repairs ? *repaired : *drawn;
        if (translucent) {
            if (!blend_art(layer, region, art.opacity)) return std::nullopt;
        } else {
            Pass pass(*m_context, *m_programs->art_compose, *m_canvas);
            if (!pass.ok()) return std::nullopt;
            pass.texture("u_layer", 0, layer);
            pass.i2("u_origin", origin.x, origin.y);
            pass.draw(region);
        }
    }
    mark_dirty(region);
    return region;
}

bool GlEngine::show_art(const ShapeArt& art, RectI area, const SelectionMask* clip) {
    area = area.intersected(bounds());
    if (area.empty() || !can_paint_art(art)) return false;
    const gl::GlContext::Scope scope(*m_context);
    if (!scope.ok() || !load_clip(clip)) return false;

    const auto prepare = [&](std::unique_ptr<gl::GlTexture>& picture) {
        if (picture && picture->width() == area.width && picture->height() == area.height)
            return picture->clear(picture->bounds(), kTransparent);
        release_texture(picture);
        picture = acquire_cleared_texture(area.width, area.height, kTransparent, true);
        return picture != nullptr;
    };
    const Point2i origin{area.x, area.y};
    bool drawn = prepare(m_art);
    if (drawn && repairs_gaps(art)) {
        drawn = prepare(m_art_drawn) && draw_art(*m_art_drawn, origin, art, clip, true) &&
                repair_art(*m_art_drawn, *m_art, origin, art);
    } else if (drawn) {
        release_texture(m_art_drawn);
        drawn = draw_art(*m_art, origin, art, clip, true);
    }
    if (!drawn) {
        release_texture(m_art);
        release_texture(m_art_drawn);
    }
    return drawn;
}

TextureHandle GlEngine::art_texture() {
    const gl::GlContext::Scope scope(*m_context);
    if (!m_art || !scope.ok()) return {};
    const gl::GlTexture* presented = copy_to_present(*m_art, m_present_art, m_present_art_slot);
    return export_texture(presented, false);
}

TextureHandle GlEngine::art_texture_async() {
    const gl::GlContext::Scope scope(*m_context);
    if (!m_art || !scope.ok()) return {};
    const gl::GlTexture* presented = copy_to_present(*m_art, m_present_art, m_present_art_slot);
    return export_texture(presented, true);
}

void GlEngine::hide_art() {
    if (!m_art && !m_art_drawn) return;
    const gl::GlContext::Scope scope(*m_context);
    release_texture(m_art);
    release_texture(m_art_drawn);
}

}  // namespace lsp
