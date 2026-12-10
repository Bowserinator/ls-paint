#include "engine/gl/gl_internal.hpp"

#include "drawing/selection/selection_ops.hpp"

namespace lsp {

RectI GlEngine::floating_footprint() const {
    if (!m_floating) return {};
    return m_floating_state.position.united(m_floating_state.origin).intersected(bounds());
}

bool GlEngine::preview_resize(SelectionMask& selection, FloatingContents& floating, RectI next) {
    stretch_contents(selection, floating, next);
    return true;
}

void GlEngine::set_floating(const FloatingContents* contents, std::optional<Rgba8> transparent) {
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
        LSP_LOG_WARN("the graphics card cannot hold the floating selection");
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
    const Rgba8 left_out = m_transparent.value_or(kTransparent);
    pass.i4("u_transparent", left_out.r, left_out.g, left_out.b, m_transparent ? 1 : 0);
    pass.draw(region);
}

PixelBuffer GlEngine::read_display(RectI region) const {
    region = region.intersected(bounds());
    if (!m_floating) return m_canvas->read(region);
    // The whole of the stale part is brought up to date, not just the part that
    // is read, so the picture the display holds stays whole.
    compose(m_display_stale.united(region));
    m_display_stale = {};
    return m_display ? m_display->read(region) : m_canvas->read(region);
}

PixelBuffer GlEngine::read_reduced(RectI area, int factor) const {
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

void GlEngine::present() {
    if (!m_floating || m_display_stale.empty()) return;
    compose(m_display_stale);
    m_display_stale = {};
}

void GlEngine::update_levels(int levels) {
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

void GlEngine::update_weighted(RectI region) {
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

void GlEngine::set_translucent(bool translucent) {
    if (translucent == m_translucent) return;
    m_translucent = translucent;
    const gl::GlContext::Scope scope(*m_context);
    m_weighted.reset();
    m_weighted_levels.clear();
}

TextureHandle GlEngine::texture(int level) {
    const gl::GlContext::Scope scope(*m_context);
    if (!scope.ok()) return {};
    present();
    level = std::max(0, level);
    {
        const Scoped timed(*m_telemetry, Step::Levels);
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
        const Scoped timed(*m_telemetry, Step::GpuWait);
        m_context->api().Finish();
    }
    return TextureHandle{shown->id(), shown->width(), shown->height()};
}

}  // namespace lsp
