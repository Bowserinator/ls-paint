#include "core/pixel_ops.hpp"

#include <cmath>
#include <cstring>
#include <span>

#if defined(__x86_64__) || defined(_M_X64) || defined(__SSE2__)
#include <emmintrin.h>
#endif
#if (defined(__GNUC__) || defined(__clang__)) && (defined(__x86_64__) || defined(__i386__)) && !defined(_MSC_VER)
#include <immintrin.h>
#define LSP_X86_RUNTIME_AVX2 1
#endif
#if defined(__aarch64__) || defined(_M_ARM64)
#include <arm_neon.h>
#endif

#include "util/math.hpp"

namespace lsp {
namespace {

#if defined(LSP_X86_RUNTIME_AVX2)
bool cpu_supports_avx2() noexcept {
    static const bool supported = [] {
        __builtin_cpu_init();
        return __builtin_cpu_supports("avx2");
    }();
    return supported;
}

__attribute__((target("avx2"))) bool row_has_transparency_avx2(const Rgba8* row, std::size_t count) noexcept {
    const __m256i alpha_mask = _mm256_set1_epi32(static_cast<int>(0xff000000u));
    std::size_t x = 0;
    for (; x + 8 <= count; x += 8) {
        const __m256i v = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(row + x));
        if (_mm256_movemask_epi8(_mm256_cmpeq_epi32(_mm256_and_si256(v, alpha_mask), alpha_mask)) != -1) {
            return true;
        }
    }
    for (; x < count; ++x) {
        if (row[x].a != kChannelMax) return true;
    }
    return false;
}
#endif

bool row_has_transparency(std::span<const Rgba8> row) noexcept {
    const Rgba8* data = row.data();
    const std::size_t count = row.size();
#if defined(LSP_X86_RUNTIME_AVX2)
    if (count >= 16 && cpu_supports_avx2()) return row_has_transparency_avx2(data, count);
#endif
    std::size_t x = 0;
#if defined(__x86_64__) || defined(_M_X64) || defined(__SSE2__)
    const __m128i alpha_mask = _mm_set1_epi32(static_cast<int>(0xff000000u));
    for (; x + 4 <= count; x += 4) {
        const __m128i v = _mm_loadu_si128(reinterpret_cast<const __m128i*>(data + x));
        if (_mm_movemask_epi8(_mm_cmpeq_epi32(_mm_and_si128(v, alpha_mask), alpha_mask)) != 0xffff) {
            return true;
        }
    }
#elif defined(__aarch64__) || defined(_M_ARM64)
    for (; x + 4 <= count; x += 4) {
        const uint8x8_t v = vld1_u8(reinterpret_cast<const std::uint8_t*>(data + x));
        const uint32x2_t a = vand_u32(vreinterpret_u32_u8(v), vdup_n_u32(0xff000000u));
        const uint32x2_t b = vdup_n_u32(0xff000000u);
        const uint8x8_t v2 = vld1_u8(reinterpret_cast<const std::uint8_t*>(data + x + 2));
        const uint32x2_t a2 = vand_u32(vreinterpret_u32_u8(v2), vdup_n_u32(0xff000000u));
        if (vminv_u32(vmin_u32(vceq_u32(a, b), vceq_u32(a2, b))) == 0) return true;
    }
#endif
    for (; x < count; ++x) {
        if (data[x].a != kChannelMax) return true;
    }
    return false;
}

}  // namespace

Rgba8 over_background(Rgba8 pixel, Rgba8 background) {
    if (pixel.a == kChannelMax) return pixel;
    if (pixel.a == 0) return {background.r, background.g, background.b, kChannelMax};
    const float alpha = unit_from_byte(pixel.a);
    const auto mix = [alpha](std::uint8_t top, std::uint8_t bottom) {
        return static_cast<std::uint8_t>(std::lround(top * alpha + bottom * (1.0f - alpha)));
    };
    return {mix(pixel.r, background.r), mix(pixel.g, background.g), mix(pixel.b, background.b), kChannelMax};
}

bool has_transparency(const PixelBuffer& source) {
    for (int y = 0; y < source.height(); ++y) {
        if (row_has_transparency(source.row(y))) return true;
    }
    return false;
}

PixelBuffer flatten_to_opaque(const PixelBuffer& source, Rgba8 background) {
    PixelBuffer result(source.width(), source.height());
    const Rgba8 opaque_bg{background.r, background.g, background.b, kChannelMax};
    for (int y = 0; y < source.height(); ++y) {
        const std::span<const Rgba8> pixels = source.row(y);
        const std::span<Rgba8> out = result.row(y);
        const std::size_t count = pixels.size();
        std::size_t x = 0;
#if defined(__x86_64__) || defined(_M_X64) || defined(__SSE2__)
        const __m128i alpha_mask = _mm_set1_epi32(static_cast<int>(0xff000000u));
        const __m128i zero = _mm_setzero_si128();
        const __m128i bg4 = _mm_set1_epi32(
            static_cast<int>(opaque_bg.r | (opaque_bg.g << 8) | (opaque_bg.b << 16) | (opaque_bg.a << 24)));
        for (; x + 4 <= count; x += 4) {
            const __m128i v = _mm_loadu_si128(reinterpret_cast<const __m128i*>(pixels.data() + x));
            const __m128i a = _mm_and_si128(v, alpha_mask);
            if (_mm_movemask_epi8(_mm_cmpeq_epi32(a, alpha_mask)) == 0xffff) {
                _mm_storeu_si128(reinterpret_cast<__m128i*>(out.data() + x), v);
                continue;
            }
            if (_mm_movemask_epi8(_mm_cmpeq_epi32(a, zero)) == 0xffff) {
                _mm_storeu_si128(reinterpret_cast<__m128i*>(out.data() + x), bg4);
                continue;
            }
            for (std::size_t k = 0; k < 4; ++k) out[x + k] = over_background(pixels[x + k], background);
        }
#endif
        for (; x < count; ++x) out[x] = over_background(pixels[x], background);
    }
    return result;
}

PixelBuffer pixels_from_rgba(const std::uint8_t* bytes, int width, int height) {
    PixelBuffer pixels(width, height);
    const std::size_t row_bytes = static_cast<std::size_t>(width) * sizeof(Rgba8);
    for (int y = 0; y < height; ++y)
        std::memcpy(pixels.row(y).data(), bytes + static_cast<std::size_t>(y) * row_bytes, row_bytes);
    return pixels;
}

}  // namespace lsp
