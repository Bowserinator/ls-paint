#include "engine/gl/gl_context.hpp"
#include "util/diag/log.hpp"

#include <optional>
#include <vector>

namespace lsp::gl {

namespace {

constexpr std::size_t kMaxPoolPackBuffers = 16;
constexpr std::size_t kMaxPoolPackBytes = 32u * 1024u * 1024u;

}  // namespace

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
    if (!m_pack_pool.empty()) {
        std::vector<UInt> ids;
        ids.reserve(m_pack_pool.size());
        for (const PackBuffer& entry : m_pack_pool) {
            if (entry.id != 0) ids.push_back(entry.id);
        }
        if (!ids.empty()) m_api.DeleteBuffers(static_cast<SizeI>(ids.size()), ids.data());
        m_pack_pool.clear();
        m_pack_pool_bytes = 0;
    }
    if (m_read_framebuffer != 0) m_api.DeleteFramebuffers(1, &m_read_framebuffer);
    if (m_draw_framebuffer != 0) m_api.DeleteFramebuffers(1, &m_draw_framebuffer);
    if (m_vertex_array != 0) m_api.DeleteVertexArrays(1, &m_vertex_array);
}

UInt GlContext::acquire_pack_buffer(std::ptrdiff_t bytes, std::ptrdiff_t* capacity) {
    if (bytes <= 0) {
        if (capacity != nullptr) *capacity = 0;
        return 0;
    }
    std::optional<std::size_t> best;
    for (std::size_t i = 0; i < m_pack_pool.size(); ++i) {
        const std::ptrdiff_t cap = m_pack_pool[i].capacity;
        if (cap >= bytes && cap <= bytes * 4 && (!best || cap < m_pack_pool[*best].capacity)) best = i;
    }
    if (best) {
        const PackBuffer entry = m_pack_pool[*best];
        m_pack_pool.erase(m_pack_pool.begin() + static_cast<std::ptrdiff_t>(*best));
        m_pack_pool_bytes -= static_cast<std::size_t>(entry.capacity);
        m_api.BindBuffer(kPixelPackBuffer, entry.id);
        if (capacity != nullptr) *capacity = entry.capacity;
        return entry.id;
    }
    UInt buffer = 0;
    if (!m_pack_pool.empty()) {
        const PackBuffer entry = m_pack_pool.front();
        m_pack_pool.erase(m_pack_pool.begin());
        m_pack_pool_bytes -= static_cast<std::size_t>(entry.capacity);
        buffer = entry.id;
    } else {
        m_api.GenBuffers(1, &buffer);
    }
    if (buffer == 0) {
        if (capacity != nullptr) *capacity = 0;
        return 0;
    }
    m_api.BindBuffer(kPixelPackBuffer, buffer);
    m_api.BufferData(kPixelPackBuffer, bytes, nullptr, kStreamRead);
    if (capacity != nullptr) *capacity = bytes;
    return buffer;
}

void GlContext::release_pack_buffer(UInt buffer, std::ptrdiff_t capacity) {
    if (buffer == 0) return;
    if (capacity <= 0 || static_cast<std::size_t>(capacity) > kMaxPoolPackBytes) {
        m_api.DeleteBuffers(1, &buffer);
        return;
    }
    const std::size_t entry_bytes = static_cast<std::size_t>(capacity);
    while (!m_pack_pool.empty() &&
           (m_pack_pool.size() >= kMaxPoolPackBuffers || m_pack_pool_bytes + entry_bytes > kMaxPoolPackBytes)) {
        const PackBuffer oldest = m_pack_pool.front();
        m_pack_pool.erase(m_pack_pool.begin());
        m_pack_pool_bytes -= static_cast<std::size_t>(oldest.capacity);
        m_api.DeleteBuffers(1, &oldest.id);
    }
    m_pack_pool.push_back({buffer, capacity});
    m_pack_pool_bytes += entry_bytes;
}

bool GlContext::take_error() {
    // A lost context reports the same error forever, so the loop is bounded.
    constexpr int kMaxErrors = 16;
    bool failed = false;
    for (int i = 0; i < kMaxErrors && m_api.GetError() != kNoError; ++i) failed = true;
    return failed;
}

}  // namespace lsp::gl
