#include "engine/gl/gl_context.hpp"
#include "util/diag/log.hpp"

#include <cstdio>

namespace lsp::gl {

GlContext::Scope::Scope(GlContext& context) : m_context(context) {
    m_context.m_mutex.lock();
    if (m_context.m_depth == 0) {
        m_ok = m_context.m_platform->make_current();
    } else {
        m_ok = true;
    }
    if (m_ok) ++m_context.m_depth;
}

GlContext::Scope::~Scope() {
    if (m_ok && --m_context.m_depth == 0) m_context.m_platform->release();
    m_context.m_mutex.unlock();
}

std::unique_ptr<GlContext> GlContext::create(std::string* error) {
    return make(error, false);
}

std::shared_ptr<GlContext> GlContext::create_sharing_current(std::string* error) {
    return make(error, true);
}

std::unique_ptr<GlContext> GlContext::make(std::string* error, bool share_with_current) {
    const auto fail = [error](std::string message) -> std::unique_ptr<GlContext> {
        if (error != nullptr) *error = std::move(message);
        return nullptr;
    };

    std::string platform_error;
    std::unique_ptr<PlatformContext> platform = create_platform_context(&platform_error, share_with_current);
    if (!platform) return fail(platform_error);

    std::unique_ptr<GlContext> context(new GlContext());
    context->m_platform = std::move(platform);
    const Scope scope(*context);
    if (!scope.ok()) return fail("the OpenGL context could not be made current");

    std::string missing;
    PlatformContext& platform_ref = *context->m_platform;
    if (!context->m_api.load([&platform_ref](const char* name) { return platform_ref.lookup(name); }, &missing)) return fail("OpenGL is missing " + missing);

    const Api& api = context->m_api;
    if (const UByte* name = api.GetString(kRenderer)) context->m_renderer = reinterpret_cast<const char*>(name);
    api.GetIntegerv(kMaxTextureSize, &context->m_max_texture_size);
    const UByte* version = api.GetString(kVersion);
    const UByte* vendor = api.GetString(kVendor);
    LSP_LOG_INFO("OpenGL vendor \"%s\", renderer \"%s\", version \"%s\", max texture %d",
                 vendor != nullptr ? reinterpret_cast<const char*>(vendor) : "?", context->m_renderer.c_str(),
                 version != nullptr ? reinterpret_cast<const char*>(version) : "?", context->m_max_texture_size);

    // The canvas holds exact 8-bit values, so nothing may alter what is
    // written, and rows are packed without padding.
    api.Disable(kDither);
    api.ColorMask(1, 1, 1, 1);
    api.PixelStorei(kUnpackAlignment, 1);
    api.PixelStorei(kPackAlignment, 1);
    api.GenFramebuffers(1, &context->m_read_framebuffer);
    api.GenFramebuffers(1, &context->m_draw_framebuffer);
    api.GenVertexArrays(1, &context->m_vertex_array);
    if (context->take_error() || context->m_read_framebuffer == 0 || context->m_draw_framebuffer == 0 ||
        context->m_vertex_array == 0)
        return fail("OpenGL could not create framebuffers");
    return context;
}

std::shared_ptr<GlContext> GlContext::shared(std::string* error) {
    static std::mutex mutex;
    static std::weak_ptr<GlContext> current;
    const std::lock_guard lock(mutex);
    if (std::shared_ptr<GlContext> existing = current.lock()) return existing;
    std::shared_ptr<GlContext> made = create(error);
    current = made;
    return made;
}

GlContext::~GlContext() {
    if (!m_platform) return;
    const Scope scope(*this);
    if (!scope.ok()) return;
    if (m_read_framebuffer != 0) m_api.DeleteFramebuffers(1, &m_read_framebuffer);
    if (m_draw_framebuffer != 0) m_api.DeleteFramebuffers(1, &m_draw_framebuffer);
    if (m_vertex_array != 0) m_api.DeleteVertexArrays(1, &m_vertex_array);
}

bool GlContext::take_error() {
    // A lost context reports the same error forever, so the loop is bounded.
    constexpr int kMaxErrors = 16;
    bool failed = false;
    for (int i = 0; i < kMaxErrors && m_api.GetError() != kNoError; ++i) failed = true;
    return failed;
}

}  // namespace lsp::gl
