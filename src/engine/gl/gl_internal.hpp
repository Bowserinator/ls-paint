#pragma once

// What the parts of the GL engine share. Only the files of the engine include it.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <span>
#include <utility>

#include "engine/gl/gl_engine.hpp"
#include "engine/gl/gl_shaders.hpp"
#include "core/limits.hpp"
#include "core/raster.hpp"
#include "util/diag/log.hpp"
#include "util/diag/telemetry.hpp"
#include "util/geometry.hpp"
#include "util/math.hpp"

namespace lsp {

[[nodiscard]] inline gl::Float unit_of(std::uint8_t channel) {
    return static_cast<gl::Float>(channel) / kChannelMaxFloat;
}

[[nodiscard]] inline std::uint64_t tile_key(int column, int row) noexcept {
    return (static_cast<std::uint64_t>(static_cast<std::uint32_t>(row)) << 32) |
           static_cast<std::uint32_t>(column);
}

}  // namespace lsp

namespace lsp {

struct GlEngine::Programs {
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
    std::unique_ptr<gl::GlProgram> transform;
    // These only serve art, which the processor can paint too, so a card that
    // refuses them still paints everything else.
    std::unique_ptr<gl::GlProgram> art_rect;
    std::unique_ptr<gl::GlProgram> art_pattern;
    std::unique_ptr<gl::GlProgram> art_repair;
    std::unique_ptr<gl::GlProgram> art_compose;
    std::unique_ptr<gl::GlProgram> art_blend;
};

// One program drawing rectangles into one picture. The context is held and the
// picture is the target for as long as the pass lives.
class GlEngine::Pass {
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
class GlEngine::SourceView final : public PickupSource {
public:
    explicit SourceView(GlEngine& owner) : m_owner(owner) {}

    [[nodiscard]] bool contains(int x, int y) const override { return m_owner.bounds().contains(x, y); }
    [[nodiscard]] Rgba8 at(int x, int y) const override { return m_owner.source_pixel(x, y); }

private:
    GlEngine& m_owner;
};

}  // namespace lsp
