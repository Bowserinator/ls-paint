#include "gl/gl_texture.hpp"

#include "config.hpp"

#include <algorithm>
#include <cstring>
#include <span>
#include <vector>

namespace lsp::gl {

namespace {

constexpr float unit_from_channel(std::uint8_t value) {
    return static_cast<float>(value) / kChannelMaxFloat;
}

// Fills `region` of the texture attached to the context's draw framebuffer.
void fill_attached(const Api& api, RectI region, Rgba8 color) {
    api.Enable(kScissorTest);
    api.Scissor(region.x, region.y, region.width, region.height);
    api.ClearColor(unit_from_channel(color.r), unit_from_channel(color.g), unit_from_channel(color.b),
                   unit_from_channel(color.a));
    api.Clear(kColorBufferBit);
    api.Disable(kScissorTest);
}

void attach(const Api& api, Enum target, UInt framebuffer, UInt texture) {
    api.BindFramebuffer(target, framebuffer);
    api.FramebufferTexture2D(target, kColorAttachment0, kTexture2D, texture, 0);
}

void detach(const Api& api, Enum target) {
    api.BindFramebuffer(target, 0);
}

}  // namespace

unsigned int GlTexture::allocate(GlContext& context, int width, int height, Rgba8 fill) {
    const Api& api = context.api();
    UInt id = 0;
    api.GenTextures(1, &id);
    api.BindTexture(kTexture2D, id);
    api.TexParameteri(kTexture2D, kTextureMinFilter, kNearest);
    api.TexParameteri(kTexture2D, kTextureMagFilter, kNearest);
    api.TexParameteri(kTexture2D, kTextureWrapS, kClampToEdge);
    api.TexParameteri(kTexture2D, kTextureWrapT, kClampToEdge);
    api.TexImage2D(kTexture2D, 0, static_cast<Int>(kRgba8), width, height, 0, kRgba, kUnsignedByte, nullptr);
    api.BindTexture(kTexture2D, 0);

    attach(api, kDrawFramebuffer, context.draw_framebuffer(), id);
    const bool complete = api.CheckFramebufferStatus(kDrawFramebuffer) == kFramebufferComplete;
    if (complete) fill_attached(api, {0, 0, width, height}, fill);
    detach(api, kDrawFramebuffer);

    if (!complete || context.take_error()) {
        api.DeleteTextures(1, &id);
        (void)context.take_error();
        return 0;
    }
    return id;
}

std::unique_ptr<GlTexture> GlTexture::create(GlContext& context, int width, int height, Rgba8 fill,
                                             std::string* error) {
    const auto fail = [error](const char* message) -> std::unique_ptr<GlTexture> {
        if (error != nullptr) *error = message;
        return nullptr;
    };
    if (width <= 0 || height <= 0) return fail("a picture needs a size");
    if (width > context.max_texture_size() || height > context.max_texture_size())
        return fail("the picture is larger than the graphics card allows");

    const GlContext::Scope scope(context);
    if (!scope.ok()) return fail("the OpenGL context could not be made current");
    const unsigned int id = allocate(context, width, height, fill);
    if (id == 0) return fail("the graphics card could not allocate the picture");

    std::unique_ptr<GlTexture> texture(new GlTexture(context));
    texture->m_id = id;
    texture->m_width = width;
    texture->m_height = height;
    return texture;
}

GlTexture::~GlTexture() {
    if (m_id == 0) return;
    const GlContext::Scope scope(m_context);
    if (scope.ok()) m_context.api().DeleteTextures(1, &m_id);
}

bool GlTexture::clear(RectI region, Rgba8 color) {
    region = region.intersected(bounds());
    if (region.empty()) return true;
    const GlContext::Scope scope(m_context);
    if (!scope.ok()) return false;
    const Api& api = m_context.api();
    attach(api, kDrawFramebuffer, m_context.draw_framebuffer(), m_id);
    fill_attached(api, region, color);
    detach(api, kDrawFramebuffer);
    return !m_context.take_error();
}

bool GlTexture::upload(RectI region, const PixelBuffer& pixels) {
    const RectI placed = RectI{region.x, region.y, pixels.width(), pixels.height()}.intersected(bounds());
    if (placed.empty()) return true;
    const GlContext::Scope scope(m_context);
    if (!scope.ok()) return false;

    // A band of rows at a time, so a large picture is never copied whole.
    const int rows_per_pass = std::max(1, static_cast<int>(kPixelBandPixels / static_cast<std::size_t>(placed.width)));
    const Api& api = m_context.api();
    api.BindTexture(kTexture2D, m_id);
    for (int top = 0; top < placed.height; top += rows_per_pass) {
        const int rows = std::min(rows_per_pass, placed.height - top);
        const std::vector<Rgba8> block =
            pixels.contiguous_copy({placed.x - region.x, placed.y - region.y + top, placed.width, rows});
        api.TexSubImage2D(kTexture2D, 0, placed.x, placed.y + top, placed.width, rows, kRgba, kUnsignedByte,
                          block.data());
    }
    api.BindTexture(kTexture2D, 0);
    return !m_context.take_error();
}

bool GlTexture::copy_from(const GlTexture& source, RectI region, Point2i destination) {
    if (&source == this) return false;
    // Clip against both pictures, keeping the two rectangles in step.
    const int dx = destination.x - region.x;
    const int dy = destination.y - region.y;
    RectI from = region.intersected(source.bounds());
    from = from.intersected({bounds().x - dx, bounds().y - dy, m_width, m_height});
    if (from.empty()) return true;

    const GlContext::Scope scope(m_context);
    if (!scope.ok()) return false;
    const Api& api = m_context.api();
    attach(api, kReadFramebuffer, m_context.read_framebuffer(), source.m_id);
    attach(api, kDrawFramebuffer, m_context.draw_framebuffer(), m_id);
    api.BlitFramebuffer(from.x, from.y, from.right(), from.bottom(), from.x + dx, from.y + dy, from.right() + dx,
                        from.bottom() + dy, kColorBufferBit, kNearest);
    detach(api, kReadFramebuffer);
    detach(api, kDrawFramebuffer);
    return !m_context.take_error();
}

bool GlTexture::resize(int width, int height, Rgba8 fill) {
    if (width <= 0 || height <= 0) return false;
    if (width == m_width && height == m_height) return true;
    if (width > m_context.max_texture_size() || height > m_context.max_texture_size()) return false;

    const GlContext::Scope scope(m_context);
    if (!scope.ok()) return false;
    GlTexture grown(m_context);
    grown.m_id = allocate(m_context, width, height, fill);
    if (grown.m_id == 0) return false;
    grown.m_width = width;
    grown.m_height = height;
    if (!grown.copy_from(*this, bounds(), {0, 0})) return false;

    std::swap(m_id, grown.m_id);
    std::swap(m_width, grown.m_width);
    std::swap(m_height, grown.m_height);
    return true;
}

bool GlTexture::bind_target() {
    const Api& api = m_context.api();
    attach(api, kDrawFramebuffer, m_context.draw_framebuffer(), m_id);
    if (api.CheckFramebufferStatus(kDrawFramebuffer) != kFramebufferComplete) {
        detach(api, kDrawFramebuffer);
        return false;
    }
    api.Viewport(0, 0, m_width, m_height);
    return true;
}

void GlTexture::release_target() {
    detach(m_context.api(), kDrawFramebuffer);
}

PixelBuffer GlTexture::read(RectI region) const {
    region = region.intersected(bounds());
    if (region.empty()) return {};
    const GlContext::Scope scope(m_context);
    if (!scope.ok()) return {};

    // A band of rows at a time, so a large picture is never held twice.
    const Api& api = m_context.api();
    const int rows_per_pass = std::max(1, static_cast<int>(kPixelBandPixels / static_cast<std::size_t>(region.width)));
    std::vector<Rgba8> rows(static_cast<std::size_t>(region.width) * static_cast<std::size_t>(rows_per_pass));
    PixelBuffer result(region.width, region.height);
    attach(api, kReadFramebuffer, m_context.read_framebuffer(), m_id);
    for (int top = 0; top < region.height; top += rows_per_pass) {
        const int count = std::min(rows_per_pass, region.height - top);
        api.ReadPixels(region.x, region.y + top, region.width, count, kRgba, kUnsignedByte, rows.data());
        for (int y = 0; y < count; ++y) {
            const auto first = rows.begin() + static_cast<std::ptrdiff_t>(y) * region.width;
            std::copy(first, first + region.width, result.row(top + y).begin());
        }
    }
    detach(api, kReadFramebuffer);
    if (m_context.take_error()) return {};
    return result;
}

std::unique_ptr<PendingRead> GlTexture::read_async(RectI region) const {
    region = region.intersected(bounds());
    if (region.empty()) return nullptr;
    const GlContext::Scope scope(m_context);
    if (!scope.ok()) return nullptr;

    const Api& api = m_context.api();
    std::unique_ptr<PendingRead> read(new PendingRead(m_context, region));
    api.GenBuffers(1, &read->m_buffer);
    api.BindBuffer(kPixelPackBuffer, read->m_buffer);
    api.BufferData(kPixelPackBuffer,
                   static_cast<std::ptrdiff_t>(region.width) * region.height * static_cast<std::ptrdiff_t>(sizeof(Rgba8)),
                   nullptr, kStreamRead);
    attach(api, kReadFramebuffer, m_context.read_framebuffer(), m_id);
    api.ReadPixels(region.x, region.y, region.width, region.height, kRgba, kUnsignedByte, nullptr);
    detach(api, kReadFramebuffer);
    api.BindBuffer(kPixelPackBuffer, 0);
    if (m_context.take_error()) return nullptr;
    return read;
}

PendingRead::~PendingRead() {
    if (m_buffer == 0) return;
    const GlContext::Scope scope(m_context);
    if (scope.ok()) m_context.api().DeleteBuffers(1, &m_buffer);
}

PixelBuffer PendingRead::take() {
    if (m_buffer == 0) return {};
    const GlContext::Scope scope(m_context);
    if (!scope.ok()) return {};

    const Api& api = m_context.api();
    std::vector<Rgba8> rows(static_cast<std::size_t>(m_area.width) * static_cast<std::size_t>(m_area.height));
    api.BindBuffer(kPixelPackBuffer, m_buffer);
    const std::ptrdiff_t bytes = static_cast<std::ptrdiff_t>(rows.size() * sizeof(Rgba8));
    if (const void* mapped = api.MapBufferRange(kPixelPackBuffer, 0, bytes, kMapReadBit)) {
        std::memcpy(rows.data(), mapped, static_cast<std::size_t>(bytes));
        api.UnmapBuffer(kPixelPackBuffer);
    }
    api.BindBuffer(kPixelPackBuffer, 0);
    api.DeleteBuffers(1, &m_buffer);
    m_buffer = 0;
    if (m_context.take_error()) return {};

    PixelBuffer result(m_area.width, m_area.height);
    for (int y = 0; y < m_area.height; ++y) {
        const auto first = rows.begin() + static_cast<std::ptrdiff_t>(y) * m_area.width;
        std::copy(first, first + m_area.width, result.row(y).begin());
    }
    return result;
}

}  // namespace lsp::gl
