#include "engine/gl/gl_internal.hpp"

#include "drawing/selection/selection_ops.hpp"

namespace lsp {

namespace {

constexpr int kRetiredTextureFrames = 4;

}  // namespace

RectI GlEngine::floating_footprint() const {
    if (!m_floating) return {};
    return m_floating_state.position.united(m_floating_state.origin).intersected(bounds());
}

bool GlEngine::preview_turn(SelectionMask& selection, FloatingContents& floating, float degrees) {
    turn_for_display(selection, floating, degrees);
    return true;
}

bool GlEngine::preview_resize(SelectionMask& selection, FloatingContents& floating, RectI next) {
    stretch_contents(selection, floating, next);
    return true;
}

void GlEngine::set_floating(const FloatingContents* contents, std::optional<Rgba8> transparent) {
    if (contents == nullptr || contents->empty()) {
        if (!m_floating) return;
        const RectI before = floating_footprint();
        m_floating = false;
        m_floating_state = {};
        release_texture(m_floating_content);
        release_texture(m_floating_mask);
        release_texture(m_floating_origin);
        m_display.reset();
        m_display_stale.clear();
        mark_levels_stale(before);
        return;
    }

    const FloatingContents& held = m_floating_state;
    const bool same_content = m_floating && held.content == contents->content;
    const bool same_mask = m_floating && same_content && held.mask == contents->mask;
    const bool same_origin =
        m_floating && held.origin == contents->origin && held.origin_mask == contents->origin_mask;
    if (same_content && same_mask && same_origin && held.position == contents->position &&
        held.fill == contents->fill && held.rotation == contents->rotation &&
        held.display_turned == contents->display_turned && m_transparent == transparent)
        return;
    const RectI before = floating_footprint();

    bool ok = true;
    if (!same_content) {
        if (!m_floating_content || m_floating_content->format() != gl::GlTexture::Format::Rgba8 ||
            m_floating_content->width() != contents->content.width() ||
            m_floating_content->height() != contents->content.height()) {
            release_texture(m_floating_content);
            m_floating_content = acquire_texture(contents->content.width(), contents->content.height(), true);
        }
        ok = m_floating_content && m_floating_content->upload(contents->content.bounds(), contents->content);
    }
    std::vector<std::uint8_t> scratch;
    if (ok && !same_mask)
        ok = upload_mask(m_floating_mask, contents->content.width(), contents->content.height(),
                         contents->mask.cells(scratch));
    if (ok && !same_origin) {
        release_texture(m_floating_origin);
        if (!contents->origin.empty() && !contents->origin_mask.empty())
            ok = upload_mask(m_floating_origin, contents->origin.width, contents->origin.height,
                             contents->origin_mask.cells(scratch));
    }
    if (!ok) {
        LSP_LOG_WARN("the graphics card cannot hold the floating selection");
        m_floating = false;
        m_floating_state = {};
        release_texture(m_floating_content);
        release_texture(m_floating_mask);
        release_texture(m_floating_origin);
        m_display.reset();
        m_display_stale.clear();
        mark_levels_stale(before);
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
    state.rotation = contents->rotation;
    state.display_turned = contents->display_turned;
    // The display has not been following the canvas while nothing floated, so
    // all of it is brought up to date when the contents first lift.
    if (!m_floating) {
        m_display_stale.clear();
        m_display_stale.add(bounds());
    }
    m_floating = true;
    m_transparent = transparent;
    const RectI after = floating_footprint();
    m_display_stale.add(before);
    m_display_stale.add(after);
    mark_levels_stale(before);
    mark_levels_stale(after);
}

void GlEngine::compose(RectI region) const {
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
    const Turn turn = turn_by(radians_from_degrees(block.rotation));
    pass.i1("u_turned", block.display_turned ? 1 : 0);
    pass.f2("u_turn", turn.cosine, turn.sine);
    const Rgba8 left_out = m_transparent.value_or(kTransparent);
    pass.i4("u_transparent", left_out.r, left_out.g, left_out.b, m_transparent ? 1 : 0);
    pass.draw(region);
}

PixelBuffer GlEngine::read_display(RectI region) const {
    region = region.intersected(bounds());
    if (!m_floating) return m_canvas->read(region);
    // The whole of the stale part is brought up to date, not just the part that
    // is read, so the picture the display holds stays whole.
    if (!m_display || m_display->width() != width() || m_display->height() != height()) {
        compose(bounds());
    } else {
        for (const RectI& rect : m_display_stale.rects()) compose(rect);
    }
    m_display_stale.clear();
    return m_display ? m_display->read(region) : m_canvas->read(region);
}

PixelBuffer GlEngine::read_reduced(RectI area, int factor) const {
    area = area.intersected(bounds());
    if (area.empty() || factor < 2) return {};
    if (m_floating) {
        if (!m_display || m_display->width() != width() || m_display->height() != height()) {
            compose(bounds());
        } else {
            for (const RectI& rect : m_display_stale.rects()) compose(rect);
        }
        m_display_stale.clear();
        if (!m_display) return {};
    }
    const int columns = ceil_div(area.width, factor);
    const int rows = ceil_div(area.height, factor);
    if (!m_reduced || m_reduced->width() < columns || m_reduced->height() < rows) {
        const int wide = std::max(columns, m_reduced ? m_reduced->width() : 0);
        const int high = std::max(rows, m_reduced ? m_reduced->height() : 0);
        release_texture(m_reduced);
        m_reduced = acquire_texture(wide, high, false);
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

void GlEngine::present() {
    if (!m_floating) return;
    if (!m_display || m_display->width() != width() || m_display->height() != height()) {
        compose(bounds());
        m_display_stale.clear();
        return;
    }
    if (m_display_stale.empty()) return;
    for (const RectI& rect : m_display_stale.rects()) compose(rect);
    m_display_stale.clear();
}

void GlEngine::update_levels(int level) {
    if (level <= 0) return;
    const RectI whole = bounds();
    while (static_cast<int>(m_levels.size()) < level) {
        m_levels.push_back(nullptr);
        DirtyRegions stale;
        stale.add(whole);
        m_level_stale.push_back(std::move(stale));
    }
    if (m_translucent) {
        while (static_cast<int>(m_weighted_levels.size()) < level) {
            m_weighted_levels.push_back(nullptr);
            DirtyRegions stale;
            stale.add(whole);
            m_weighted_levels_stale.push_back(std::move(stale));
        }
    }

    const auto cells_for = [](const DirtyRegions& regions, int factor, RectI target_bounds) {
        DirtyRegions out;
        for (const RectI& region : regions.rects()) {
            const int x0 = region.x / factor;
            const int y0 = region.y / factor;
            const int x1 = ceil_div(region.right(), factor);
            const int y1 = ceil_div(region.bottom(), factor);
            out.add(RectI{x0, y0, x1 - x0, y1 - y0}.intersected(target_bounds));
        }
        return out;
    };

    const gl::GlTexture* source = m_floating && m_display ? m_display.get() : m_canvas.get();
    int source_width = width();
    int source_height = height();
    for (int current = 1; current <= level; ++current) {
        const std::size_t index = static_cast<std::size_t>(current - 1);
        const int factor = 1 << current;
        const int level_w = ceil_div(width(), factor);
        const int level_h = ceil_div(height(), factor);
        const RectI level_bounds{0, 0, level_w, level_h};
        const bool build_plain = current < level || !m_translucent;
        gl::GlTexture* target = m_levels[index].get();
        if (build_plain) {
            if (target == nullptr) {
                m_levels[index] = gl::GlTexture::create_uninitialized(*m_context, level_w, level_h);
                target = m_levels[index].get();
                if (target == nullptr) return;
                m_level_stale[index].clear();
                m_level_stale[index].add(whole);
            }
            if (!m_level_stale[index].empty()) {
                const DirtyRegions cells = cells_for(m_level_stale[index], factor, level_bounds);
                if (!cells.empty()) {
                    Pass pass(*m_context, *m_programs->reduce, *target);
                    if (!pass.ok()) return;
                    pass.texture("u_source", 0, *source);
                    pass.i4("u_area", 0, 0, source_width, source_height);
                    pass.i1("u_factor", 2);
                    pass.i1("u_premultiply", 0);
                    for (const RectI& rect : cells.rects()) pass.draw(rect);
                }
                m_level_stale[index].clear();
            }
        }
        if (m_translucent && current == level) {
            std::unique_ptr<gl::GlTexture>& weighted = m_weighted_levels[index];
            if (!weighted) {
                weighted = gl::GlTexture::create_uninitialized(*m_context, level_w, level_h);
                m_weighted_levels_stale[index].clear();
                m_weighted_levels_stale[index].add(whole);
            }
            if (weighted && !m_weighted_levels_stale[index].empty()) {
                const DirtyRegions redo = cells_for(m_weighted_levels_stale[index], factor, level_bounds);
                if (!redo.empty()) {
                    Pass pass(*m_context, *m_programs->reduce, *weighted);
                    if (!pass.ok()) return;
                    pass.texture("u_source", 0, *source);
                    pass.i4("u_area", 0, 0, source_width, source_height);
                    pass.i1("u_factor", 2);
                    pass.i1("u_premultiply", 1);
                    for (const RectI& rect : redo.rects()) pass.draw(rect);
                }
                m_weighted_levels_stale[index].clear();
            }
        }
        source = target;
        source_width = level_w;
        source_height = level_h;
    }
}

void GlEngine::update_weighted() {
    if (!m_weighted || m_weighted->width() != width() || m_weighted->height() != height()) {
        m_weighted = gl::GlTexture::create_uninitialized(*m_context, width(), height());
        m_weighted_stale.clear();
        m_weighted_stale.add(bounds());
    }
    if (!m_weighted || m_weighted_stale.empty()) return;
    Pass pass(*m_context, *m_programs->reduce, *m_weighted);
    if (!pass.ok()) return;
    pass.texture("u_source", 0, m_floating && m_display ? *m_display : *m_canvas);
    pass.i4("u_area", 0, 0, width(), height());
    pass.i1("u_factor", 1);
    pass.i1("u_premultiply", 1);
    for (const RectI& region : m_weighted_stale.rects()) pass.draw(region);
    m_weighted_stale.clear();
}

void GlEngine::set_translucent(bool translucent) {
    if (translucent == m_translucent) return;
    m_translucent = translucent;
    const gl::GlContext::Scope scope(*m_context);
    m_weighted.reset();
    m_weighted_stale.clear();
    m_weighted_levels.clear();
    m_weighted_levels_stale.clear();
    if (m_translucent) m_weighted_stale.add(bounds());
}

TextureHandle GlEngine::export_texture(const gl::GlTexture* shown, bool async) {
    if (shown == nullptr) return {};
    const gl::Api& api = m_context->api();
    gl::Sync sync = nullptr;
    {
        const Scoped timed(*m_telemetry, Step::GpuWait);
        sync = api.FenceSync(gl::kSyncGpuCommandsComplete, 0);
        if (sync != nullptr) {
            if (async) {
                api.Flush();
                return TextureHandle{shown->id(), shown->width(), shown->height(),
                                     reinterpret_cast<std::uintptr_t>(sync)};
            }
            (void)api.ClientWaitSync(sync, gl::kSyncFlushCommandsBit, gl::kTimeoutIgnored);
            api.DeleteSync(sync);
        } else {
            api.Finish();
        }
    }
    return TextureHandle{shown->id(), shown->width(), shown->height()};
}

const gl::GlTexture* GlEngine::copy_to_present(const gl::GlTexture& source,
                                               std::array<std::unique_ptr<gl::GlTexture>, 2>& ring,
                                               std::size_t& next_slot) {
    std::unique_ptr<gl::GlTexture>& target = ring[next_slot];
    if (!target || target->width() != source.width() || target->height() != source.height()) {
        std::unique_ptr<gl::GlTexture> replacement =
            gl::GlTexture::create_uninitialized(*m_context, source.width(), source.height());
        if (!replacement) return nullptr;
        if (target) m_retired_present.push_back({std::move(target), kRetiredTextureFrames});
        target = std::move(replacement);
    }
    if (!target->copy_from(source, source.bounds(), {0, 0})) return nullptr;
    const gl::GlTexture* result = target.get();
    next_slot = (next_slot + 1) % ring.size();
    return result;
}

TextureHandle GlEngine::prepare_display_texture(int level, bool async) {
    const gl::GlContext::Scope scope(*m_context);
    if (!scope.ok()) return {};
    present();
    level = std::max(0, level);
    {
        const Scoped timed(*m_telemetry, Step::Levels);
        if (level > 0) {
            update_levels(level);
        } else if (m_translucent) {
            update_weighted();
        }
    }
    const std::size_t copy = static_cast<std::size_t>(std::max(level - 1, 0));
    const gl::GlTexture* shown = nullptr;
    if (level == 0) {
        shown = m_translucent ? m_weighted.get() : m_floating && m_display ? m_display.get() : m_canvas.get();
    } else if (m_translucent) {
        shown = copy < m_weighted_levels.size() ? m_weighted_levels[copy].get() : nullptr;
    } else {
        shown = copy < m_levels.size() ? m_levels[copy].get() : nullptr;
    }
    if (shown == nullptr) return {};
    const gl::GlTexture* presented = copy_to_present(*shown, m_present_display, m_present_display_slot);
    return export_texture(presented, async);
}

TextureHandle GlEngine::texture(int level) {
    return prepare_display_texture(level, false);
}

TextureHandle GlEngine::texture_async(int level) {
    return prepare_display_texture(level, true);
}

void GlEngine::wait_texture_sync(const TextureHandle& handle) {
    if (handle.sync == 0) return;
    const gl::GlContext::Scope scope(*m_context);
    if (!scope.ok()) return;
    const auto sync = reinterpret_cast<gl::Sync>(handle.sync);
    const gl::Api& api = m_context->api();
    (void)api.ClientWaitSync(sync, gl::kSyncFlushCommandsBit, gl::kTimeoutIgnored);
    api.DeleteSync(sync);
}

void GlEngine::release_retired_textures() {
    if (m_retired_present.empty()) return;
    std::vector<std::unique_ptr<gl::GlTexture>> expired;
    std::size_t keep = 0;
    for (std::size_t i = 0; i < m_retired_present.size(); ++i) {
        RetiredTexture& entry = m_retired_present[i];
        if (--entry.frames_left <= 0) {
            expired.push_back(std::move(entry.texture));
        } else {
            if (keep != i) m_retired_present[keep] = std::move(entry);
            ++keep;
        }
    }
    m_retired_present.resize(keep);
    if (expired.empty()) return;
    const gl::GlContext::Scope scope(*m_context);
    if (!scope.ok()) {
        for (std::unique_ptr<gl::GlTexture>& texture : expired) {
            m_retired_present.push_back({std::move(texture), 1});
        }
        return;
    }
    expired.clear();
}

}  // namespace lsp
