#include "engine/gl/gl_texture.hpp"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <vector>

#include "core/limits.hpp"
#include "util/math.hpp"

namespace lsp::gl {

namespace {

constexpr std::size_t kMaxStripBytes = 32u * 1024u * 1024u;
constexpr std::size_t kMaxPackedPboBytes = 16u * 1024u * 1024u;

void attach(const Api& api, Enum target, unsigned int framebuffer, unsigned int texture) {
    api.BindFramebuffer(target, framebuffer);
    api.FramebufferTexture2D(target, kColorAttachment0, kTexture2D, texture, 0);
}

void detach(const Api& api, Enum target) {
    api.FramebufferTexture2D(target, kColorAttachment0, kTexture2D, 0, 0);
    api.BindFramebuffer(target, 0);
}

void fill_attached(const Api& api, RectI region, Rgba8 color) {
    api.Enable(kScissorTest);
    api.Scissor(region.x, region.y, region.width, region.height);
    api.ClearColor(unit_from_byte(color.r), unit_from_byte(color.g), unit_from_byte(color.b),
                   unit_from_byte(color.a));
    api.Clear(kColorBufferBit);
    api.Disable(kScissorTest);
}

}  // namespace

unsigned int GlTexture::allocate(GlContext& context, int width, int height, std::optional<Rgba8> fill,
                                   Format format) {
    const Api& api = context.api();
    unsigned int id = 0;
    api.GenTextures(1, &id);
    if (id == 0) return 0;

    const Int internal_format = format == Format::R8 ? static_cast<Int>(kR8) : static_cast<Int>(kRgba8);
    const Enum pixel_format = format == Format::R8 ? kRed : kRgba;
    api.BindTexture(kTexture2D, id);
    api.TexParameteri(kTexture2D, kTextureMinFilter, kNearest);
    api.TexParameteri(kTexture2D, kTextureMagFilter, kNearest);
    api.TexParameteri(kTexture2D, kTextureWrapS, kClampToEdge);
    api.TexParameteri(kTexture2D, kTextureWrapT, kClampToEdge);
    api.TexImage2D(kTexture2D, 0, internal_format, width, height, 0, pixel_format, kUnsignedByte, nullptr);
    api.BindTexture(kTexture2D, 0);

    if (fill) {
        attach(api, kDrawFramebuffer, context.draw_framebuffer(), id);
        fill_attached(api, {0, 0, width, height}, *fill);
        detach(api, kDrawFramebuffer);
    }

    if (context.take_error()) {
        api.DeleteTextures(1, &id);
        return 0;
    }
    return id;
}

std::unique_ptr<GlTexture> GlTexture::create_internal(GlContext& context, int width, int height,
                                                      std::optional<Rgba8> fill, std::string* error, Format format) {
    const auto fail = [error](const char* message) -> std::unique_ptr<GlTexture> {
        if (error != nullptr) *error = message;
        return nullptr;
    };
    if (width <= 0 || height <= 0) return fail("a picture needs a size");
    if (width > context.max_texture_size() || height > context.max_texture_size())
        return fail("the picture is larger than the graphics card allows");
    const GlContext::Scope scope(context);
    if (!scope.ok()) return fail("the OpenGL context could not be made current");
    const unsigned int id = allocate(context, width, height, fill, format);
    if (id == 0) return fail("the graphics card could not allocate the picture");
    std::unique_ptr<GlTexture> texture(new GlTexture(context, format));
    texture->m_id = id;
    texture->m_width = width;
    texture->m_height = height;
    return texture;
}

std::unique_ptr<GlTexture> GlTexture::create(GlContext& context, int width, int height, Rgba8 fill,
                                             std::string* error, Format format) {
    return create_internal(context, width, height, fill, error, format);
}

std::unique_ptr<GlTexture> GlTexture::create_uninitialized(GlContext& context, int width, int height,
                                                           std::string* error, Format format) {
    return create_internal(context, width, height, std::nullopt, error, format);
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
    return upload_regions({&region, 1}, {&pixels, 1});
}

bool GlTexture::upload_regions(std::span<const RectI> regions, std::span<const PixelBuffer> sources) {
    if (m_format != Format::Rgba8) return false;
    const std::size_t count = std::min(regions.size(), sources.size());
    if (count == 0) return true;
    const GlContext::Scope scope(m_context);
    if (!scope.ok()) return false;
    const Api& api = m_context.api();
    api.BindTexture(kTexture2D, m_id);
    std::vector<Rgba8> scratch;
    for (std::size_t i = 0; i < count; ++i) {
        const RectI& region = regions[i];
        const PixelBuffer& pixels = sources[i];
        const RectI placed = RectI{region.x, region.y, pixels.width(), pixels.height()}.intersected(bounds());
        if (placed.empty()) continue;
        if (pixels.band_count() == 1 && placed.x == region.x && placed.y == region.y &&
            placed.width == pixels.width() && placed.height == pixels.height()) {
            api.TexSubImage2D(kTexture2D, 0, placed.x, placed.y, placed.width, placed.height, kRgba, kUnsignedByte,
                              pixels.band(0)->data());
            continue;
        }
        const int rows_per_pass =
            std::max(1, static_cast<int>(kPixelBandPixels / static_cast<std::size_t>(placed.width)));
        for (int top = 0; top < placed.height; top += rows_per_pass) {
            const int rows = std::min(rows_per_pass, placed.height - top);
            const std::size_t needed = static_cast<std::size_t>(placed.width) * static_cast<std::size_t>(rows);
            scratch.resize(needed);
            const int src_x = placed.x - region.x;
            const int src_y = placed.y - region.y + top;
            const std::size_t row_bytes = static_cast<std::size_t>(placed.width) * sizeof(Rgba8);
            for (int r = 0; r < rows; ++r) {
                std::memcpy(scratch.data() + static_cast<std::size_t>(r) * placed.width,
                            pixels.row(src_y + r).data() + src_x, row_bytes);
            }
            api.TexSubImage2D(kTexture2D, 0, placed.x, placed.y + top, placed.width, rows, kRgba, kUnsignedByte,
                              scratch.data());
        }
    }
    api.BindTexture(kTexture2D, 0);
    return !m_context.take_error();
}

bool GlTexture::upload_r8(RectI region, std::span<const std::uint8_t> cells, int row_stride) {
    if (m_format != Format::R8) return false;
    if (row_stride <= 0) row_stride = region.width;
    const RectI placed = region.intersected(bounds());
    if (placed.empty()) return true;
    const std::size_t required =
        static_cast<std::size_t>(placed.y - region.y + placed.height - 1) * static_cast<std::size_t>(row_stride) +
        static_cast<std::size_t>(placed.x - region.x + placed.width);
    if (cells.size() < required) return false;
    const GlContext::Scope scope(m_context);
    if (!scope.ok()) return false;
    const Api& api = m_context.api();
    api.BindTexture(kTexture2D, m_id);
    const int src_x = placed.x - region.x;
    const int src_y = placed.y - region.y;
    if (placed.width == row_stride && src_x == 0) {
        api.TexSubImage2D(kTexture2D, 0, placed.x, placed.y, placed.width, placed.height, kRed, kUnsignedByte,
                          cells.data() + static_cast<std::size_t>(src_y) * static_cast<std::size_t>(row_stride));
    } else {
        std::vector<std::uint8_t> packed(static_cast<std::size_t>(placed.width) *
                                         static_cast<std::size_t>(placed.height));
        for (int r = 0; r < placed.height; ++r) {
            std::memcpy(packed.data() + static_cast<std::size_t>(r) * static_cast<std::size_t>(placed.width),
                        cells.data() + static_cast<std::size_t>(src_y + r) * static_cast<std::size_t>(row_stride) +
                            static_cast<std::size_t>(src_x),
                        static_cast<std::size_t>(placed.width));
        }
        api.TexSubImage2D(kTexture2D, 0, placed.x, placed.y, placed.width, placed.height, kRed, kUnsignedByte,
                          packed.data());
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
    GlTexture grown(m_context, m_format);
    grown.m_id = allocate(m_context, width, height, fill, m_format);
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
    if (region.empty() || m_format != Format::Rgba8) return {};
    const GlContext::Scope scope(m_context);
    if (!scope.ok()) return {};
    const Api& api = m_context.api();
    PixelBuffer result = PixelBuffer::allocated(region.width, region.height);
    if (result.width() != region.width || result.height() != region.height) return {};
    attach(api, kReadFramebuffer, m_context.read_framebuffer(), m_id);
    for (int index = 0; index < result.band_count(); ++index) {
        const RectI rows = result.band_rows(index);
        api.ReadPixels(region.x, region.y + rows.y, region.width, rows.height, kRgba, kUnsignedByte,
                       result.band(index)->data());
    }
    detach(api, kReadFramebuffer);
    if (m_context.take_error()) return {};
    return result;
}

std::vector<PixelBuffer> GlTexture::read_regions(std::span<const RectI> regions) const {
    if (regions.empty() || m_format != Format::Rgba8) return {};
    const GlContext::Scope scope(m_context);
    if (!scope.ok()) return {};
    RectI union_rect;
    long long sum_pixels = 0;
    int non_empty = 0;
    std::vector<RectI> clipped;
    clipped.reserve(regions.size());
    for (const RectI& region : regions) {
        const RectI r = region.intersected(bounds());
        clipped.push_back(r);
        if (r.empty()) continue;
        union_rect = union_rect.united(r);
        sum_pixels += static_cast<long long>(r.width) * r.height;
        ++non_empty;
    }
    if (non_empty == 0) return std::vector<PixelBuffer>(regions.size());
    const long long union_pixels = static_cast<long long>(union_rect.width) * union_rect.height;
    if (non_empty > 1 && union_pixels <= sum_pixels * 2) {
        const PixelBuffer whole = read(union_rect);
        if (whole.width() != union_rect.width || whole.height() != union_rect.height) return {};
        std::vector<PixelBuffer> results(clipped.size());
        for (std::size_t i = 0; i < clipped.size(); ++i) {
            if (clipped[i].empty()) continue;
            results[i] = whole.copy_region(
                {clipped[i].x - union_rect.x, clipped[i].y - union_rect.y, clipped[i].width, clipped[i].height});
        }
        return results;
    }
    std::unique_ptr<PendingRegionRead> pending = read_regions_async(clipped);
    return pending ? pending->take() : std::vector<PixelBuffer>{};
}

std::unique_ptr<PendingRead> GlTexture::read_async(RectI region) const {
    region = region.intersected(bounds());
    if (region.empty() || m_format != Format::Rgba8) return nullptr;
    const GlContext::Scope scope(m_context);
    if (!scope.ok()) return nullptr;
    const Api& api = m_context.api();
    std::unique_ptr<PendingRead> read(new PendingRead(m_context, region));
    const std::ptrdiff_t bytes =
        static_cast<std::ptrdiff_t>(region.width) * region.height * static_cast<std::ptrdiff_t>(sizeof(Rgba8));
    read->m_buffer = m_context.acquire_pack_buffer(bytes, &read->m_capacity);
    if (read->m_buffer == 0) return nullptr;
    attach(api, kReadFramebuffer, m_context.read_framebuffer(), m_id);
    api.ReadPixels(region.x, region.y, region.width, region.height, kRgba, kUnsignedByte, nullptr);
    detach(api, kReadFramebuffer);
    api.BindBuffer(kPixelPackBuffer, 0);
    read->m_sync = api.FenceSync(kSyncGpuCommandsComplete, 0);
    api.Flush();
    if (m_context.take_error()) return nullptr;
    return read;
}

std::unique_ptr<PendingRegionRead> GlTexture::read_regions_async(std::span<const RectI> regions) const {
    if (m_format != Format::Rgba8) return nullptr;
    const GlContext::Scope scope(m_context);
    if (!scope.ok()) return nullptr;
    std::unique_ptr<PendingRegionRead> read(new PendingRegionRead(m_context));
    read->m_areas.reserve(regions.size());
    read->m_valid.reserve(regions.size());
    RectI union_rect;
    long long sum_pixels = 0;
    int non_empty = 0;
    for (const RectI& region : regions) {
        const RectI r = region.intersected(bounds());
        read->m_areas.push_back(r);
        const bool ok = !r.empty();
        read->m_valid.push_back(ok);
        if (!ok) continue;
        union_rect = union_rect.united(r);
        sum_pixels += static_cast<long long>(r.width) * r.height;
        ++non_empty;
    }
    if (non_empty == 0) return read;

    const Api& api = m_context.api();
    const long long union_pixels = static_cast<long long>(union_rect.width) * union_rect.height;
    read->m_dense = non_empty > 1 && union_pixels <= sum_pixels * 2;

    if (read->m_dense) {
        const int strip_rows = std::max(
            1, static_cast<int>(kMaxStripBytes / (static_cast<std::size_t>(union_rect.width) * sizeof(Rgba8))));
        for (int y = union_rect.y; y < union_rect.bottom(); y += strip_rows) {
            const int h = std::min(strip_rows, union_rect.bottom() - y);
            const std::ptrdiff_t bytes =
                static_cast<std::ptrdiff_t>(union_rect.width) * h * static_cast<std::ptrdiff_t>(sizeof(Rgba8));
            read->m_strips.push_back({{union_rect.x, y, union_rect.width, h}, 0, 0, bytes});
        }
        attach(api, kReadFramebuffer, m_context.read_framebuffer(), m_id);
        for (PendingRegionRead::Strip& strip : read->m_strips) {
            strip.buffer = m_context.acquire_pack_buffer(strip.bytes, &strip.capacity);
            if (strip.buffer == 0) {
                detach(api, kReadFramebuffer);
                api.BindBuffer(kPixelPackBuffer, 0);
                return nullptr;
            }
            api.ReadPixels(strip.area.x, strip.area.y, strip.area.width, strip.area.height, kRgba, kUnsignedByte,
                           nullptr);
        }
        detach(api, kReadFramebuffer);
        api.BindBuffer(kPixelPackBuffer, 0);
    } else {
        PendingRegionRead::PackedChunk current;
        for (std::size_t i = 0; i < read->m_areas.size(); ++i) {
            if (!read->m_valid[i]) continue;
            const RectI& r = read->m_areas[i];
            const std::ptrdiff_t bytes =
                static_cast<std::ptrdiff_t>(r.width) * r.height * static_cast<std::ptrdiff_t>(sizeof(Rgba8));
            if (!current.items.empty() &&
                static_cast<std::size_t>(current.bytes + bytes) > kMaxPackedPboBytes) {
                read->m_chunks.push_back(std::move(current));
                current = {};
            }
            current.items.push_back({i, r, current.bytes});
            current.bytes += bytes;
        }
        if (!current.items.empty()) read->m_chunks.push_back(std::move(current));

        attach(api, kReadFramebuffer, m_context.read_framebuffer(), m_id);
        for (PendingRegionRead::PackedChunk& chunk : read->m_chunks) {
            chunk.buffer = m_context.acquire_pack_buffer(chunk.bytes, &chunk.capacity);
            if (chunk.buffer == 0) {
                detach(api, kReadFramebuffer);
                api.BindBuffer(kPixelPackBuffer, 0);
                return nullptr;
            }
            for (const PendingRegionRead::PackedItem& item : chunk.items) {
                api.ReadPixels(item.area.x, item.area.y, item.area.width, item.area.height, kRgba, kUnsignedByte,
                               reinterpret_cast<void*>(static_cast<std::uintptr_t>(item.offset)));
            }
        }
        detach(api, kReadFramebuffer);
        api.BindBuffer(kPixelPackBuffer, 0);
    }

    read->m_sync = api.FenceSync(kSyncGpuCommandsComplete, 0);
    api.Flush();
    if (m_context.take_error()) return nullptr;
    return read;
}

PendingRead::~PendingRead() {
    if (m_buffer == 0 && m_sync == nullptr) return;
    const GlContext::Scope scope(m_context);
    if (!scope.ok()) return;
    if (m_sync != nullptr) {
        m_context.api().DeleteSync(m_sync);
        m_sync = nullptr;
    }
    if (m_buffer != 0) {
        m_context.release_pack_buffer(m_buffer, m_capacity);
        m_buffer = 0;
        m_capacity = 0;
    }
}

PixelBuffer PendingRead::take() {
    if (m_buffer == 0) return {};
    const GlContext::Scope scope(m_context);
    if (!scope.ok()) return {};
    const Api& api = m_context.api();
    if (m_sync != nullptr) {
        (void)api.ClientWaitSync(m_sync, kSyncFlushCommandsBit, kTimeoutIgnored);
        api.DeleteSync(m_sync);
        m_sync = nullptr;
    }
    PixelBuffer result = PixelBuffer::allocated(m_area.width, m_area.height);
    api.BindBuffer(kPixelPackBuffer, m_buffer);
    const std::ptrdiff_t bytes =
        static_cast<std::ptrdiff_t>(m_area.width) * m_area.height * static_cast<std::ptrdiff_t>(sizeof(Rgba8));
    bool mapped_ok = false;
    if (const void* mapped = api.MapBufferRange(kPixelPackBuffer, 0, bytes, kMapReadBit)) {
        const auto* source = static_cast<const Rgba8*>(mapped);
        for (int index = 0; index < result.band_count(); ++index) {
            const RectI rows = result.band_rows(index);
            const std::size_t count =
                static_cast<std::size_t>(rows.height) * static_cast<std::size_t>(m_area.width);
            std::memcpy(result.band(index)->data(),
                        source + static_cast<std::ptrdiff_t>(rows.y) * m_area.width, count * sizeof(Rgba8));
        }
        api.UnmapBuffer(kPixelPackBuffer);
        mapped_ok = true;
    }
    api.BindBuffer(kPixelPackBuffer, 0);
    m_context.release_pack_buffer(m_buffer, m_capacity);
    m_buffer = 0;
    m_capacity = 0;
    if (m_context.take_error() || !mapped_ok) return {};
    return result;
}

PendingRegionRead::~PendingRegionRead() {
    if (m_strips.empty() && m_chunks.empty() && m_sync == nullptr) return;
    const GlContext::Scope scope(m_context);
    if (!scope.ok()) return;
    if (m_sync != nullptr) {
        m_context.api().DeleteSync(m_sync);
        m_sync = nullptr;
    }
    for (const Strip& strip : m_strips) m_context.release_pack_buffer(strip.buffer, strip.capacity);
    for (const PackedChunk& chunk : m_chunks) m_context.release_pack_buffer(chunk.buffer, chunk.capacity);
    m_strips.clear();
    m_chunks.clear();
}

std::vector<PixelBuffer> PendingRegionRead::take() {
    std::vector<PixelBuffer> results(m_areas.size());
    if (m_strips.empty() && m_chunks.empty()) return results;
    const GlContext::Scope scope(m_context);
    if (!scope.ok()) return {};
    const Api& api = m_context.api();
    if (m_sync != nullptr) {
        (void)api.ClientWaitSync(m_sync, kSyncFlushCommandsBit, kTimeoutIgnored);
        api.DeleteSync(m_sync);
        m_sync = nullptr;
    }
    bool mapped_ok = true;

    if (m_dense) {
        for (std::size_t i = 0; i < m_areas.size(); ++i) {
            if (m_valid[i]) results[i] = PixelBuffer::allocated(m_areas[i].width, m_areas[i].height);
        }
        for (const Strip& strip : m_strips) {
            api.BindBuffer(kPixelPackBuffer, strip.buffer);
            const void* mapped = api.MapBufferRange(kPixelPackBuffer, 0, strip.bytes, kMapReadBit);
            if (mapped == nullptr) {
                mapped_ok = false;
                break;
            }
            const auto* base = static_cast<const Rgba8*>(mapped);
            for (std::size_t i = 0; i < m_areas.size(); ++i) {
                if (!m_valid[i]) continue;
                const RectI hit = m_areas[i].intersected(strip.area);
                if (hit.empty()) continue;
                const std::size_t row_bytes = static_cast<std::size_t>(hit.width) * sizeof(Rgba8);
                for (int y = hit.y; y < hit.bottom(); ++y) {
                    const Rgba8* src = base + static_cast<std::ptrdiff_t>(y - strip.area.y) * strip.area.width +
                                       (hit.x - strip.area.x);
                    Rgba8* dst = results[i].row(y - m_areas[i].y).data() + (hit.x - m_areas[i].x);
                    std::memcpy(dst, src, row_bytes);
                }
            }
            api.UnmapBuffer(kPixelPackBuffer);
        }
    } else {
        for (const PackedChunk& chunk : m_chunks) {
            api.BindBuffer(kPixelPackBuffer, chunk.buffer);
            const void* mapped = api.MapBufferRange(kPixelPackBuffer, 0, chunk.bytes, kMapReadBit);
            if (mapped == nullptr) {
                mapped_ok = false;
                break;
            }
            const auto* base = static_cast<const Rgba8*>(mapped);
            for (const PackedItem& item : chunk.items) {
                PixelBuffer buf = PixelBuffer::allocated(item.area.width, item.area.height);
                const Rgba8* src = base + (item.offset / static_cast<std::ptrdiff_t>(sizeof(Rgba8)));
                for (int band = 0; band < buf.band_count(); ++band) {
                    const RectI rows = buf.band_rows(band);
                    const std::size_t count =
                        static_cast<std::size_t>(rows.height) * static_cast<std::size_t>(item.area.width);
                    std::memcpy(buf.band(band)->data(),
                                src + static_cast<std::ptrdiff_t>(rows.y) * item.area.width, count * sizeof(Rgba8));
                }
                results[item.index] = std::move(buf);
            }
            api.UnmapBuffer(kPixelPackBuffer);
        }
    }

    api.BindBuffer(kPixelPackBuffer, 0);
    for (const Strip& strip : m_strips) m_context.release_pack_buffer(strip.buffer, strip.capacity);
    for (const PackedChunk& chunk : m_chunks) m_context.release_pack_buffer(chunk.buffer, chunk.capacity);
    m_strips.clear();
    m_chunks.clear();
    if (m_context.take_error() || !mapped_ok) return {};
    return results;
}

}  // namespace lsp::gl
