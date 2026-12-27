#include "engine/gl/gl_internal.hpp"

#include <algorithm>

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

    const RectI domain = m_clipped ? m_clip_area : bounds();
    if (!domain.contains(seed.x, seed.y)) return RectI{};

    std::unique_ptr<gl::GlTexture> base[2] = {
        acquire_texture(domain.width, domain.height, true), acquire_texture(domain.width, domain.height, true)};
    std::unique_ptr<gl::GlTexture> scan[2] = {
        acquire_texture(domain.width, domain.height, true), acquire_texture(domain.width, domain.height, true)};
    std::unique_ptr<gl::GlTexture> rows;
    if (!base[0] || !base[1] || !scan[0] || !scan[1]) {
        for (auto& tex : base) release_texture(tex);
        for (auto& tex : scan) release_texture(tex);
        return std::nullopt;
    }
    struct MultiRelease {
        const GlEngine& engine;
        std::unique_ptr<gl::GlTexture> (&base)[2];
        std::unique_ptr<gl::GlTexture> (&scan)[2];
        std::unique_ptr<gl::GlTexture>& rows;
        ~MultiRelease() {
            engine.release_texture(base[0]);
            engine.release_texture(base[1]);
            engine.release_texture(scan[0]);
            engine.release_texture(scan[1]);
            engine.release_texture(rows);
        }
    } release_guard{*this, base, scan, rows};
    (void)release_guard;
    const gl::Api& api = m_context->api();
    const RectI local{0, 0, domain.width, domain.height};
    const Programs& programs = *m_programs;
    const int block_cols = ceil_div(domain.width, 64);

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
        if (draw.query == 0) return std::nullopt;
        api.Viewport(0, 0, domain.width, domain.height);

        for (const gl::GlTexture* target : {base[0].get(), base[1].get(), scan[0].get(), scan[1].get()}) {
            draw.bind_target(*target);
            if (api.CheckFramebufferStatus(gl::kDrawFramebuffer) != gl::kFramebufferComplete) return std::nullopt;
        }

        const auto set_static = [&](const gl::GlProgram& prog) {
            prog.use();
            api.Uniform2i(prog.uniform("u_target"), domain.width, domain.height);
            api.Uniform4i(prog.uniform("u_rect"), local.x, local.y, local.width, local.height);
        };

        set_static(*programs.fill_scan_start);
        api.Uniform2i(programs.fill_scan_start->uniform("u_size"), domain.width, domain.height);
        set_static(*programs.fill_scan_step);
        api.Uniform2i(programs.fill_scan_step->uniform("u_size"), domain.width, domain.height);
        set_static(*programs.fill_merge);
        set_static(*programs.fill_diff);
        set_static(*programs.fill_extent_blocks);
        api.Uniform4i(programs.fill_extent_blocks->uniform("u_rect"), 0, 0, block_cols, domain.height);
        api.Uniform1i(programs.fill_extent_blocks->uniform("u_width"), domain.width);

        const bool use_clip = m_clipped && m_clip_texture != nullptr;
        set_static(*programs.fill_init);
        draw.bind_target(*base[0]);
        draw.bind_tex(0, *programs.fill_init, "u_canvas", *m_canvas);
        draw.bind_tex(1, *programs.fill_init, "u_clip", use_clip ? *m_clip_texture : *m_dummy);
        api.Uniform4i(programs.fill_init->uniform("u_replaced"), target.r, target.g, target.b, target.a);
        api.Uniform2i(programs.fill_init->uniform("u_seed"), seed.x, seed.y);
        api.Uniform2i(programs.fill_init->uniform("u_origin"), domain.x, domain.y);
        api.Uniform2i(programs.fill_init->uniform("u_clip_origin"), use_clip ? m_clip_area.x : 0,
                      use_clip ? m_clip_area.y : 0);
        api.Uniform2i(programs.fill_init->uniform("u_clip_size"), use_clip ? m_clip_area.width : 0,
                      use_clip ? m_clip_area.height : 0);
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
            spread({1, 0}, domain.width);
            current = 1 - current;
            spread({0, 1}, domain.height);
            const bool changed = differ(*base[current], *base[1 - current]);
            if (m_context->take_error()) return std::nullopt;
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
    rows = acquire_texture(1, domain.height, true);
    if (!rows) return std::nullopt;
    {
        Pass pass(*m_context, *programs.fill_extent, *rows);
        if (!pass.ok()) return std::nullopt;
        pass.texture("u_blocks", 0, *scan[0]);
        pass.i1("u_blocks_count", block_cols);
        pass.draw({0, 0, 1, domain.height});
    }
    const PixelBuffer extents = rows->read({0, 0, 1, domain.height});
    if (extents.height() != domain.height) return std::nullopt;
    RectI area;
    for (int y = 0; y < domain.height; ++y) {
        const Rgba8 row = extents.at(0, y);
        const int first = row.r | (row.g << 8);
        const int last = row.b | (row.a << 8);
        if (last == 0) continue;
        area = area.united({domain.x + first - 1, domain.y + y, last - first + 1, 1});
    }
    if (area.empty()) return RectI{};

    record(area);
    Pass pass(*m_context, *programs.fill_paint, *m_canvas);
    if (!pass.ok()) return std::nullopt;
    pass.texture("u_base", 0, *base[current]);
    pass.i2("u_origin", domain.x, domain.y);
    pass.f4("u_color", unit_of(color.r), unit_of(color.g), unit_of(color.b), unit_of(color.a));
    pass.draw(area);
    return area;
}

RectI GlEngine::fill_on_processor(Point2i seed, Rgba8 color, const SelectionMask* clip) {
    if (!bounds().contains(seed.x, seed.y)) return {};
    const bool has_clip = clip != nullptr && clip->active() && !clip->empty();
    if (has_clip && !clip->contains(seed.x, seed.y)) return {};
    const PixelBuffer seed_pixel = m_canvas->read({seed.x, seed.y, 1, 1});
    if (seed_pixel.width() != 1 || seed_pixel.height() != 1) return {};
    const Rgba8 target = seed_pixel.at(0, 0);
    if (target == color) return {};

    const RectI limit = has_clip ? bounds().intersected(clip->bounds()) : bounds();
    if (!limit.contains(seed.x, seed.y)) return {};

    constexpr int kTileSize = kBlurChunkSize;
    const int cols = ceil_div(limit.width, kTileSize);
    const int rows = ceil_div(limit.height, kTileSize);
    struct Tile {
        RectI area;
        PixelBuffer pixels;
        bool loaded = false;
        bool dirty = false;
    };
    std::vector<Tile> tiles(static_cast<std::size_t>(cols) * static_cast<std::size_t>(rows));
    bool read_failed = false;
    const auto ensure_tile = [&](int col, int row) -> Tile* {
        Tile& tile = tiles[grid_index(col, row, cols)];
        if (!tile.loaded) {
            tile.area = RectI{limit.x + col * kTileSize, limit.y + row * kTileSize, kTileSize, kTileSize}
                            .intersected(limit);
            tile.pixels = m_canvas->read(tile.area);
            tile.loaded = true;
            if (tile.pixels.width() != tile.area.width || tile.pixels.height() != tile.area.height) {
                read_failed = true;
                return nullptr;
            }
        }
        return &tile;
    };
    const auto clip_row_for = [&](int y) { return has_clip ? clip->row(y) : MaskRow{}; };

    RectI dirty;
    std::vector<std::pair<int, int>> seeds{{seed.x, seed.y}};
    while (!seeds.empty() && !read_failed) {
        const auto [seed_x, y] = seeds.back();
        seeds.pop_back();
        const MaskRow clip_row = clip_row_for(y);
        if (!clip_row.contains(seed_x)) continue;

        const int row_idx = (y - limit.y) / kTileSize;
        const int seed_col = (seed_x - limit.x) / kTileSize;
        Tile* seed_tile = ensure_tile(seed_col, row_idx);
        if (seed_tile == nullptr) break;
        const std::span<Rgba8> seed_row = seed_tile->pixels.row(y - seed_tile->area.y);
        if (seed_row[static_cast<std::size_t>(seed_x - seed_tile->area.x)] != target) continue;

        int left = seed_x;
        for (int col = seed_col; col >= 0 && !read_failed; --col) {
            Tile* tile = (col == seed_col) ? seed_tile : ensure_tile(col, row_idx);
            if (tile == nullptr) break;
            const std::span<const Rgba8> pixels = std::as_const(tile->pixels).row(y - tile->area.y);
            const int stop = tile->area.x;
            const int start = (col == seed_col) ? seed_x - 1 : tile->area.right() - 1;
            bool stopped = false;
            for (int x = start; x >= stop; --x) {
                if (!clip_row.contains(x) || pixels[static_cast<std::size_t>(x - stop)] != target) {
                    stopped = true;
                    break;
                }
                left = x;
            }
            if (stopped) break;
        }

        int right = seed_x;
        for (int col = seed_col; col < cols && !read_failed; ++col) {
            Tile* tile = (col == seed_col) ? seed_tile : ensure_tile(col, row_idx);
            if (tile == nullptr) break;
            const std::span<const Rgba8> pixels = std::as_const(tile->pixels).row(y - tile->area.y);
            const int stop = tile->area.right();
            const int start = (col == seed_col) ? seed_x + 1 : tile->area.x;
            bool stopped = false;
            for (int x = start; x < stop; ++x) {
                if (!clip_row.contains(x) || pixels[static_cast<std::size_t>(x - tile->area.x)] != target) {
                    stopped = true;
                    break;
                }
                right = x;
            }
            if (stopped) break;
        }
        if (read_failed) break;

        const int first_col = (left - limit.x) / kTileSize;
        const int last_col = (right - limit.x) / kTileSize;
        for (int col = first_col; col <= last_col; ++col) {
            Tile* tile = ensure_tile(col, row_idx);
            if (tile == nullptr) break;
            const int x0 = std::max(left, tile->area.x);
            const int x1 = std::min(right, tile->area.right() - 1);
            const std::span<Rgba8> row_pixels = tile->pixels.row(y - tile->area.y);
            std::fill_n(row_pixels.data() + (x0 - tile->area.x), x1 - x0 + 1, color);
            tile->dirty = true;
        }
        dirty = dirty.united({left, y, right - left + 1, 1});

        for (const int next_y : {y - 1, y + 1}) {
            if (next_y < limit.y || next_y >= limit.bottom()) continue;
            const MaskRow next_clip = clip_row_for(next_y);
            const int next_row_idx = (next_y - limit.y) / kTileSize;
            bool in_span = false;
            for (int col = first_col; col <= last_col && !read_failed; ++col) {
                Tile* tile = ensure_tile(col, next_row_idx);
                if (tile == nullptr) break;
                const std::span<const Rgba8> next_pixels = std::as_const(tile->pixels).row(next_y - tile->area.y);
                const int x0 = std::max(left, tile->area.x);
                const int x1 = std::min(right, tile->area.right() - 1);
                for (int x = x0; x <= x1; ++x) {
                    const bool match = next_clip.contains(x) &&
                                       next_pixels[static_cast<std::size_t>(x - tile->area.x)] == target;
                    if (match && !in_span) seeds.emplace_back(x, next_y);
                    in_span = match;
                }
            }
        }
    }
    if (read_failed || dirty.empty()) return {};

    std::vector<RectI> regions;
    std::vector<PixelBuffer> sources;
    for (Tile& tile : tiles) {
        if (!tile.dirty) continue;
        regions.push_back(tile.area);
        sources.push_back(std::move(tile.pixels));
    }
    record_regions(regions);
    (void)m_canvas->upload_regions(regions, sources);
    mark_dirty(dirty);
    return dirty;
}

}  // namespace lsp
