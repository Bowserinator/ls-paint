#include "engine/gl/gl_internal.hpp"

namespace lsp {

namespace {

// The most rounds of spreading a flood is given before the card gives up.
constexpr int kMaxFloodRounds = 1 << 20;

}  // namespace

RectI GlEngine::fill(Point2i seed, Rgba8 color, const SelectionMask* clip) {
    const Scoped timed(*m_telemetry, Step::Fill);
    if (!bounds().contains(seed.x, seed.y)) return {};
    if (clip != nullptr && !clip->contains(seed.x, seed.y)) return {};
    if (const std::optional<RectI> area = fill_on_card(seed, color, clip)) {
        mark_dirty(*area);
        return *area;
    }
    return fill_on_processor(seed, color, clip);
}

std::optional<RectI> GlEngine::fill_on_card(Point2i seed, Rgba8 color, const SelectionMask* clip) {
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

RectI GlEngine::fill_on_processor(Point2i seed, Rgba8 color, const SelectionMask* clip) {
    PixelBuffer pixels = m_canvas->read(bounds());
    if (pixels.width() != width() || pixels.height() != height()) return {};
    const SelectionMask open;
    const RectI area = raster::flood_fill(pixels, seed, color, clip != nullptr ? *clip : open);
    if (area.empty()) return {};
    record(area);
    (void)m_canvas->upload(area, pixels.copy_region(area));
    mark_dirty(area);
    return area;
}

}  // namespace lsp
