#include "engine/gl/gl_internal.hpp"

namespace lsp {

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

bool GlEngine::can_paint_art(const FlatArt& art) const noexcept {
    if (!m_programs || !m_programs->art_rect) return false;
    return !repairs_gaps(art) || (m_programs->art_repair && m_programs->art_compose);
}

bool GlEngine::draw_art_layers(gl::GlTexture& target, Point2i origin, const FlatArt& art, bool* drew) {
    const RectI extent{origin.x, origin.y, target.width(), target.height()};
    const gl::Api& api = m_context->api();
    const bool use_clip = m_clipped && m_clip_texture != nullptr;
    for (const FlatLayer& layer : art.layers) {
        m_scratch_ints.clear();
        m_scratch_ints.reserve(layer.rects.size() * kRectInts);
        for (const RectI& raw : layer.rects) {
            const RectI rect = raw.intersected(extent);
            if (!rect.empty()) m_scratch_ints.insert(m_scratch_ints.end(), {rect.x, rect.y, rect.width, rect.height});
        }
        if (m_scratch_ints.empty()) continue;

        Pass pass(*m_context, *m_programs->art_rect, target);
        if (!pass.ok()) return false;
        pass.f4("u_color", static_cast<float>(layer.color.r), static_cast<float>(layer.color.g),
                static_cast<float>(layer.color.b), static_cast<float>(layer.color.a));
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
    }
    return true;
}

bool GlEngine::repair_art(const gl::GlTexture& layer, gl::GlTexture& repaired, Point2i origin,
                                 const FlatArt& art) {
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

std::optional<RectI> GlEngine::paint_art(const FlatArt& art, const SelectionMask* clip) {
    if (m_stroking || !can_paint_art(art)) return std::nullopt;
    const gl::GlContext::Scope scope(*m_context);
    if (!scope.ok()) return std::nullopt;
    const RectI region = art_region(art, bounds());
    if (region.empty()) return RectI{};
    if (!load_clip(clip)) return std::nullopt;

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
    if (repairs) {
        drawn = acquire_cleared_texture(region.width, region.height, kTransparent, true);
        repaired = acquire_texture(region.width, region.height, true);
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

bool GlEngine::show_art(const FlatArt& art, RectI area, const SelectionMask* clip) {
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
        drawn = prepare(m_art_drawn) && draw_art_layers(*m_art_drawn, origin, art) &&
                repair_art(*m_art_drawn, *m_art, origin, art);
    } else if (drawn) {
        release_texture(m_art_drawn);
        drawn = draw_art_layers(*m_art, origin, art);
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
    return export_texture(m_art.get(), false);
}

TextureHandle GlEngine::art_texture_async() {
    const gl::GlContext::Scope scope(*m_context);
    if (!m_art || !scope.ok()) return {};
    return export_texture(m_art.get(), true);
}

void GlEngine::hide_art() {
    if (!m_art && !m_art_drawn) return;
    const gl::GlContext::Scope scope(*m_context);
    release_texture(m_art);
    release_texture(m_art_drawn);
}

}  // namespace lsp
