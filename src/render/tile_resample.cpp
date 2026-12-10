#include "render/tile_resample.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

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
#include "util/parallel.hpp"
#include "util/simd.hpp"

namespace lsp {

namespace {

constexpr int kMaxQuickLevel = 4;

// The source samples one row or column of output pixels reads, and how much
// each counts.
struct AxisTaps {
    std::vector<int> first;  // first sample read, before clamping to the grid
    std::vector<int> count;
    std::vector<std::size_t> offset;
    std::vector<float> weight;
    int lowest = 0;   // the samples all lie within [lowest, highest]
    int highest = 0;
};

// Tent weights of radius `radius` samples around each output pixel's centre.
AxisTaps axis_taps(int start, int length, double scale, int factor, double radius, int samples) {
    AxisTaps taps;
    taps.first.resize(static_cast<std::size_t>(length));
    taps.count.resize(static_cast<std::size_t>(length));
    taps.offset.resize(static_cast<std::size_t>(length));
    int lowest = samples - 1;
    int highest = 0;
    for (int i = 0; i < length; ++i) {
        const double centre = (start + i + 0.5) / scale / factor - 0.5;
        const int first = static_cast<int>(std::ceil(centre - radius));
        const int last = static_cast<int>(std::floor(centre + radius));
        const std::size_t at = static_cast<std::size_t>(i);
        taps.first[at] = first;
        taps.count[at] = last - first + 1;
        taps.offset[at] = taps.weight.size();
        double total = 0.0;
        const std::size_t begin = taps.weight.size();
        for (int j = first; j <= last; ++j) {
            const double w = std::max(0.0, 1.0 - std::abs(j - centre) / radius);
            taps.weight.push_back(static_cast<float>(w));
            total += w;
        }
        for (std::size_t k = begin; k < taps.weight.size(); ++k)
            taps.weight[k] = static_cast<float>(taps.weight[k] / total);
        lowest = std::min(lowest, std::clamp(first, 0, samples - 1));
        highest = std::max(highest, std::clamp(last, 0, samples - 1));
    }
    taps.lowest = lowest;
    taps.highest = std::max(lowest, highest);
    return taps;
}

inline Rgba8 reduce_scalar_block(const Rgba8* const* rows, int row_count, int x0, int x_count) {
    std::uint32_t red = 0;
    std::uint32_t green = 0;
    std::uint32_t blue = 0;
    std::uint32_t alpha = 0;
    for (int sy = 0; sy < row_count; ++sy) {
        const Rgba8* row = rows[sy] + x0;
        for (int sx = 0; sx < x_count; ++sx) {
            const Rgba8 pixel = row[sx];
            red += static_cast<std::uint32_t>(pixel.r) * pixel.a;
            green += static_cast<std::uint32_t>(pixel.g) * pixel.a;
            blue += static_cast<std::uint32_t>(pixel.b) * pixel.a;
            alpha += pixel.a;
        }
    }
    const std::uint32_t count = static_cast<std::uint32_t>(row_count) * static_cast<std::uint32_t>(x_count);
    const std::uint32_t half = alpha / 2;
    return Rgba8{
        alpha == 0 ? std::uint8_t{0} : static_cast<std::uint8_t>((red + half) / alpha),
        alpha == 0 ? std::uint8_t{0} : static_cast<std::uint8_t>((green + half) / alpha),
        alpha == 0 ? std::uint8_t{0} : static_cast<std::uint8_t>((blue + half) / alpha),
        static_cast<std::uint8_t>((alpha + count / 2) / count),
    };
}

#if defined(__x86_64__) || defined(_M_X64) || defined(__SSE2__)
inline __m128i reduce_2x2_translucent_sse2(__m128i r0, __m128i r1, __m128i zero, __m128i rgb_mask,
                                           __m128i alpha_one) {
    // Low 2 pixels of r0 and r1 correspond to 1 output pixel, high 2 pixels to the next.
    const auto accumulate_pair = [&](__m128i a, __m128i b) {
        const __m128i aw =
            _mm_or_si128(_mm_and_si128(_mm_shufflelo_epi16(_mm_shufflehi_epi16(a, _MM_SHUFFLE(3, 3, 3, 3)),
                                                             _MM_SHUFFLE(3, 3, 3, 3)),
                                       rgb_mask),
                         alpha_one);
        const __m128i bw =
            _mm_or_si128(_mm_and_si128(_mm_shufflelo_epi16(_mm_shufflehi_epi16(b, _MM_SHUFFLE(3, 3, 3, 3)),
                                                             _MM_SHUFFLE(3, 3, 3, 3)),
                                       rgb_mask),
                         alpha_one);
        const __m128i pa = _mm_mullo_epi16(a, aw);
        const __m128i pb = _mm_mullo_epi16(b, bw);
        const __m128i a0 = _mm_unpacklo_epi16(pa, zero);
        const __m128i a1 = _mm_unpackhi_epi16(pa, zero);
        const __m128i b0 = _mm_unpacklo_epi16(pb, zero);
        const __m128i b1 = _mm_unpackhi_epi16(pb, zero);
        return _mm_add_epi32(_mm_add_epi32(a0, a1), _mm_add_epi32(b0, b1));
    };

    const __m128i lo0 = _mm_unpacklo_epi8(r0, zero);
    const __m128i lo1 = _mm_unpacklo_epi8(r1, zero);
    const __m128i hi0 = _mm_unpackhi_epi8(r0, zero);
    const __m128i hi1 = _mm_unpackhi_epi8(r1, zero);
    const __m128i sum0 = accumulate_pair(lo0, lo1);
    const __m128i sum1 = accumulate_pair(hi0, hi1);

    alignas(16) std::uint32_t s[8];
    _mm_store_si128(reinterpret_cast<__m128i*>(s), sum0);
    _mm_store_si128(reinterpret_cast<__m128i*>(s + 4), sum1);

    std::uint32_t packed0 = 0;
    std::uint32_t packed1 = 0;
    const auto finish_pixel = [](const std::uint32_t* v) -> std::uint32_t {
        const std::uint32_t alpha = v[3];
        if (alpha == 0) return 0u;
        const std::uint32_t half = alpha >> 1;
        const std::uint32_t r = (v[0] + half) / alpha;
        const std::uint32_t g = (v[1] + half) / alpha;
        const std::uint32_t b = (v[2] + half) / alpha;
        const std::uint32_t a = (alpha + 2u) >> 2;
        return r | (g << 8) | (b << 16) | (a << 24);
    };
    packed0 = finish_pixel(s);
    packed1 = finish_pixel(s + 4);
    return _mm_set_epi32(0, 0, static_cast<int>(packed1), static_cast<int>(packed0));
}

int reduce_row_factor2_sse2(const Rgba8* row0, const Rgba8* row1, int full_width, Rgba8* out_row) {
    const __m128i zero = _mm_setzero_si128();
    const __m128i alpha_mask = _mm_set1_epi32(static_cast<int>(0xff000000u));
    const __m128i two16 = _mm_set1_epi16(2);
    const __m128i rgb_mask = _mm_set_epi16(0, -1, -1, -1, 0, -1, -1, -1);
    const __m128i alpha_one = _mm_set_epi16(1, 0, 0, 0, 1, 0, 0, 0);

    int x = 0;
    for (; x + 4 <= full_width; x += 4) {
        const __m128i a0 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(row0 + x * 2));
        const __m128i a1 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(row0 + x * 2 + 4));
        const __m128i b0 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(row1 + x * 2));
        const __m128i b1 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(row1 + x * 2 + 4));
        const __m128i anded = _mm_and_si128(_mm_and_si128(a0, a1), _mm_and_si128(b0, b1));
        if (_mm_movemask_epi8(_mm_cmpeq_epi32(_mm_and_si128(anded, alpha_mask), alpha_mask)) == 0xffff) {
            const auto avg_two = [&](__m128i r0, __m128i r1) {
                const __m128i s0 = _mm_shuffle_epi32(r0, _MM_SHUFFLE(3, 1, 2, 0));
                const __m128i s1 = _mm_shuffle_epi32(r1, _MM_SHUFFLE(3, 1, 2, 0));
                const __m128i e0 = _mm_unpacklo_epi8(s0, zero);
                const __m128i o0 = _mm_unpackhi_epi8(s0, zero);
                const __m128i e1 = _mm_unpacklo_epi8(s1, zero);
                const __m128i o1 = _mm_unpackhi_epi8(s1, zero);
                const __m128i sum = _mm_add_epi16(_mm_add_epi16(e0, o0), _mm_add_epi16(e1, o1));
                return _mm_srli_epi16(_mm_add_epi16(sum, two16), 2);
            };
            const __m128i out = _mm_packus_epi16(avg_two(a0, b0), avg_two(a1, b1));
            _mm_storeu_si128(reinterpret_cast<__m128i*>(out_row + x), out);
        } else {
            const __m128i lo = reduce_2x2_translucent_sse2(a0, b0, zero, rgb_mask, alpha_one);
            const __m128i hi = reduce_2x2_translucent_sse2(a1, b1, zero, rgb_mask, alpha_one);
            _mm_storeu_si128(reinterpret_cast<__m128i*>(out_row + x), _mm_unpacklo_epi64(lo, hi));
        }
    }
    return x;
}
#endif

#if defined(LSP_X86_RUNTIME_AVX2)
__attribute__((target("avx2"))) int reduce_row_factor2_avx2(const Rgba8* row0, const Rgba8* row1, int full_width,
                                                            Rgba8* out_row) {
    const __m256i zero = _mm256_setzero_si256();
    const __m256i alpha_mask = _mm256_set1_epi32(static_cast<int>(0xff000000u));
    const __m256i two16 = _mm256_set1_epi16(2);
    const __m128i zero128 = _mm_setzero_si128();
    const __m128i rgb_mask = _mm_set_epi16(0, -1, -1, -1, 0, -1, -1, -1);
    const __m128i alpha_one = _mm_set_epi16(1, 0, 0, 0, 1, 0, 0, 0);

    int x = 0;
    for (; x + 8 <= full_width; x += 8) {
        const __m256i a0 = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(row0 + x * 2));
        const __m256i a1 = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(row0 + x * 2 + 8));
        const __m256i b0 = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(row1 + x * 2));
        const __m256i b1 = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(row1 + x * 2 + 8));
        const __m256i anded = _mm256_and_si256(_mm256_and_si256(a0, a1), _mm256_and_si256(b0, b1));
        if (_mm256_movemask_epi8(_mm256_cmpeq_epi32(_mm256_and_si256(anded, alpha_mask), alpha_mask)) == -1) {
            const __m256i s00 = _mm256_shuffle_epi32(a0, _MM_SHUFFLE(3, 1, 2, 0));
            const __m256i s01 = _mm256_shuffle_epi32(b0, _MM_SHUFFLE(3, 1, 2, 0));
            const __m256i sum0 = _mm256_add_epi16(
                _mm256_add_epi16(_mm256_unpacklo_epi8(s00, zero), _mm256_unpackhi_epi8(s00, zero)),
                _mm256_add_epi16(_mm256_unpacklo_epi8(s01, zero), _mm256_unpackhi_epi8(s01, zero)));
            const __m256i avg0 = _mm256_srli_epi16(_mm256_add_epi16(sum0, two16), 2);

            const __m256i s10 = _mm256_shuffle_epi32(a1, _MM_SHUFFLE(3, 1, 2, 0));
            const __m256i s11 = _mm256_shuffle_epi32(b1, _MM_SHUFFLE(3, 1, 2, 0));
            const __m256i sum1 = _mm256_add_epi16(
                _mm256_add_epi16(_mm256_unpacklo_epi8(s10, zero), _mm256_unpackhi_epi8(s10, zero)),
                _mm256_add_epi16(_mm256_unpacklo_epi8(s11, zero), _mm256_unpackhi_epi8(s11, zero)));
            const __m256i avg1 = _mm256_srli_epi16(_mm256_add_epi16(sum1, two16), 2);

            const __m256i packed = _mm256_packus_epi16(avg0, avg1);
            const __m256i out = _mm256_permute4x64_epi64(packed, _MM_SHUFFLE(3, 1, 2, 0));
            _mm256_storeu_si256(reinterpret_cast<__m256i*>(out_row + x), out);
        } else {
            const __m128i p01 = reduce_2x2_translucent_sse2(_mm256_castsi256_si128(a0), _mm256_castsi256_si128(b0),
                                                            zero128, rgb_mask, alpha_one);
            const __m128i p23 = reduce_2x2_translucent_sse2(_mm256_extracti128_si256(a0, 1),
                                                            _mm256_extracti128_si256(b0, 1), zero128, rgb_mask,
                                                            alpha_one);
            const __m128i p45 = reduce_2x2_translucent_sse2(_mm256_castsi256_si128(a1), _mm256_castsi256_si128(b1),
                                                            zero128, rgb_mask, alpha_one);
            const __m128i p67 = reduce_2x2_translucent_sse2(_mm256_extracti128_si256(a1, 1),
                                                            _mm256_extracti128_si256(b1, 1), zero128, rgb_mask,
                                                            alpha_one);
            _mm_storeu_si128(reinterpret_cast<__m128i*>(out_row + x), _mm_unpacklo_epi64(p01, p23));
            _mm_storeu_si128(reinterpret_cast<__m128i*>(out_row + x + 4), _mm_unpacklo_epi64(p45, p67));
        }
    }
    return x;
}

bool cpu_supports_avx2() noexcept {
    static const bool supported = [] {
        __builtin_cpu_init();
        return __builtin_cpu_supports("avx2");
    }();
    return supported;
}
#endif

#if defined(__aarch64__) || defined(_M_ARM64)
int reduce_row_factor2_neon(const Rgba8* row0, const Rgba8* row1, int full_width, Rgba8* out_row) {
    int x = 0;
    for (; x + 4 <= full_width; x += 4) {
        const uint8x8x4_t a = vld4_u8(reinterpret_cast<const std::uint8_t*>(row0 + x * 2));
        const uint8x8x4_t b = vld4_u8(reinterpret_cast<const std::uint8_t*>(row1 + x * 2));
        const uint8x8_t min_a = vmin_u8(a.val[3], b.val[3]);
        if (vminv_u8(min_a) == 255) {
            const auto avg_ch = [](uint8x8_t c0, uint8x8_t c1) {
                const uint16x4_t p0 = vpaddl_u8(c0);
                const uint16x4_t p1 = vpaddl_u8(c1);
                return vmovn_u16(vrshrq_n_u16(vaddq_u16(vcombine_u16(p0, vdup_n_u16(0)),
                                                        vcombine_u16(p1, vdup_n_u16(0))),
                                              2));
            };
            const uint8x8_t r = avg_ch(a.val[0], b.val[0]);
            const uint8x8_t g = avg_ch(a.val[1], b.val[1]);
            const uint8x8_t bl = avg_ch(a.val[2], b.val[2]);
            const uint8x8_t al = vdup_n_u8(255);
            const uint8x8x4_t packed{{r, g, bl, al}};
            uint8_t tmp[32];
            vst4_u8(tmp, packed);
            std::memcpy(out_row + x, tmp, 16);
        } else {
            for (int k = 0; k < 4; ++k) {
                const Rgba8* rows[2]{row0, row1};
                out_row[x + k] = reduce_scalar_block(rows, 2, (x + k) * 2, 2);
            }
        }
    }
    return x;
}
#endif

}  // namespace

DeviceBox united(const DeviceBox& a, const DeviceBox& b) {
    const int left = std::min(a.x, b.x);
    const int top = std::min(a.y, b.y);
    return {left, top, std::max(a.x + a.width, b.x + b.width) - left,
            std::max(a.y + a.height, b.y + b.height) - top};
}

PixelGrid cropped(const PixelGrid& grid, const DeviceBox& outer, const DeviceBox& part) {
    PixelGrid out;
    out.width = std::max(0, part.width);
    out.height = std::max(0, part.height);
    out.pixels.resize(static_cast<std::size_t>(out.width) * static_cast<std::size_t>(out.height));
    for (int y = 0; y < out.height; ++y) {
        const auto from = grid.pixels.begin() +
                          static_cast<std::ptrdiff_t>(grid_index(part.x - outer.x, part.y - outer.y + y, grid.width));
        std::copy(from, from + out.width, out.pixels.begin() + static_cast<std::ptrdiff_t>(grid_index(0, y, out.width)));
    }
    return out;
}

namespace {

// Reduces whole blocks `first` to `count` of a row, each `factor` pixels wide
// and tall with `factor` a power of two, to one pixel each. `rows` holds the
// block's `factor` source rows. Returns the block that comes next.
LSP_MULTIVERSION
int reduce_row_blocks(const Rgba8* const* rows, int factor, int first, int count, unsigned area_shift,
                      Rgba8* out_row) {
    const std::uint32_t block_count = static_cast<std::uint32_t>(factor) * static_cast<std::uint32_t>(factor);
    for (int x = first; x < count; ++x) {
        const int x_start = x * factor;
        std::uint32_t red = 0, green = 0, blue = 0, alpha = 0;
        std::uint32_t opaque_r = 0, opaque_g = 0, opaque_b = 0;
        std::uint32_t min_alpha = 255;
        for (int sy = 0; sy < factor; ++sy) {
            const Rgba8* row = rows[sy] + x_start;
            for (int sx = 0; sx < factor; ++sx) {
                const Rgba8 px = row[sx];
                min_alpha = std::min<std::uint32_t>(min_alpha, px.a);
                opaque_r += px.r;
                opaque_g += px.g;
                opaque_b += px.b;
                red += static_cast<std::uint32_t>(px.r) * px.a;
                green += static_cast<std::uint32_t>(px.g) * px.a;
                blue += static_cast<std::uint32_t>(px.b) * px.a;
                alpha += px.a;
            }
        }
        if (min_alpha == 255) {
            const std::uint32_t half_count = block_count >> 1;
            out_row[x] = Rgba8{static_cast<std::uint8_t>((opaque_r + half_count) >> area_shift),
                               static_cast<std::uint8_t>((opaque_g + half_count) >> area_shift),
                               static_cast<std::uint8_t>((opaque_b + half_count) >> area_shift), kChannelMax};
        } else if (alpha == 0) {
            out_row[x] = kTransparent;
        } else {
            const std::uint32_t half = alpha >> 1;
            out_row[x] = Rgba8{static_cast<std::uint8_t>((red + half) / alpha),
                               static_cast<std::uint8_t>((green + half) / alpha),
                               static_cast<std::uint8_t>((blue + half) / alpha),
                               static_cast<std::uint8_t>((alpha + (block_count >> 1)) >> area_shift)};
        }
    }
    return count;
}

}  // namespace

void box_reduced_into(const PixelBuffer& source, RectI area, int factor, Rgba8* destination, int destination_stride) {
    const int width = ceil_div(area.width, factor);
    const int height = ceil_div(area.height, factor);
    if (width <= 0 || height <= 0 || destination == nullptr) return;
    if (factor == 1) {
        parallel_for(static_cast<std::size_t>(height), [&](std::size_t row_index) {
            const auto row = source.row(area.y + static_cast<int>(row_index))
                                 .subspan(static_cast<std::size_t>(area.x), static_cast<std::size_t>(area.width));
            std::copy(row.begin(), row.end(),
                      destination + static_cast<std::ptrdiff_t>(row_index) * destination_stride);
        });
        return;
    }

    const int full_width = area.width / factor;
    const bool even_count_pow2 = std::has_single_bit(static_cast<unsigned>(factor));
    const unsigned area_shift =
        even_count_pow2 ? static_cast<unsigned>(std::countr_zero(static_cast<unsigned>(factor))) * 2u : 0u;

    parallel_for(static_cast<std::size_t>(height), [&](std::size_t row_index) {
        const int y = static_cast<int>(row_index);
        const int y_start = y * factor;
        const int row_count = std::min((y + 1) * factor, area.height) - y_start;
        Rgba8* out_row = destination + static_cast<std::ptrdiff_t>(y) * destination_stride;

        const Rgba8* stack_rows[32];
        std::vector<const Rgba8*> heap_rows;
        const Rgba8** rows = stack_rows;
        if (row_count > static_cast<int>(std::size(stack_rows))) {
            heap_rows.resize(static_cast<std::size_t>(row_count));
            rows = heap_rows.data();
        }
        for (int sy = 0; sy < row_count; ++sy) rows[sy] = source.row(area.y + y_start + sy).data() + area.x;

        int x = 0;
        if (factor == 2 && row_count == 2) {
#if defined(LSP_X86_RUNTIME_AVX2)
            if (cpu_supports_avx2() && full_width >= 8) {
                x = reduce_row_factor2_avx2(rows[0], rows[1], full_width, out_row);
            }
#endif
#if defined(__x86_64__) || defined(_M_X64) || defined(__SSE2__)
            if (x + 4 <= full_width) {
                x += reduce_row_factor2_sse2(rows[0] + x * 2, rows[1] + x * 2, full_width - x, out_row + x);
            }
#elif defined(__aarch64__) || defined(_M_ARM64)
            if (full_width >= 4) {
                x = reduce_row_factor2_neon(rows[0], rows[1], full_width, out_row);
            }
#endif
        }

        if (row_count == factor && even_count_pow2 && factor > 2)
            x = reduce_row_blocks(rows, factor, x, full_width, area_shift, out_row);

        for (; x < width; ++x) {
            const int x_start = x * factor;
            const int x_count = std::min(x_start + factor, area.width) - x_start;
            out_row[x] = reduce_scalar_block(rows, row_count, x_start, x_count);
        }
    });
}

PixelGrid box_reduced(const PixelBuffer& source, RectI area, int factor) {
    PixelGrid grid;
    grid.width = ceil_div(area.width, factor);
    grid.height = ceil_div(area.height, factor);
    grid.pixels.resize(static_cast<std::size_t>(grid.width) * static_cast<std::size_t>(grid.height));
    box_reduced_into(source, area, factor, grid.pixels.data(), grid.width);
    return grid;
}

int quick_level(double scale) {
    if (scale >= 1.0) return 0;
    return std::clamp(static_cast<int>(std::floor(-std::log2(scale) + 0.5)), 0, kMaxQuickLevel);
}

int resample_level(double scale) {
    if (scale >= 0.5) return 0;
    return std::max(0, static_cast<int>(std::floor(-std::log2(scale))) - 1);
}

float resample_overlap(double scale) { return static_cast<float>(2.0 / scale); }

float tile_edge(float doc, float zoom, float dpr, int extent) {
    const auto size = static_cast<float>(extent);
    return doc >= size ? size * zoom * dpr : std::round(doc * zoom * dpr);
}

DeviceBox tile_device_box(int column, int row, int tile_size, float overlap, float zoom, float dpr,
                          int canvas_width, int canvas_height) {
    const auto span = [&](int index, int extent) {
        const float near = tile_edge(static_cast<float>(index * tile_size), zoom, dpr, extent);
        const float far = tile_edge(static_cast<float>((index + 1) * tile_size) + overlap, zoom, dpr, extent);
        return std::pair{round_to_int(near), std::max(1, round_to_int(far - near))};
    };
    const auto [x, width] = span(column, canvas_width);
    const auto [y, height] = span(row, canvas_height);
    return {x, y, width, height};
}

PixelGrid resampled(const PixelBuffer& source, DeviceBox box, double scale) {
    PixelGrid out;
    out.width = std::max(0, box.width);
    out.height = std::max(0, box.height);
    out.pixels.assign(static_cast<std::size_t>(out.width) * static_cast<std::size_t>(out.height),
                      kTransparent);
    if (out.pixels.empty() || source.width() <= 0 || source.height() <= 0) return out;

    const int factor = 1 << resample_level(scale);
    const double radius = 1.0 / (scale * factor);
    const int mip_width = ceil_div(source.width(), factor);
    const int mip_height = ceil_div(source.height(), factor);
    const AxisTaps columns = axis_taps(box.x, out.width, scale, factor, radius, mip_width);
    const AxisTaps rows = axis_taps(box.y, out.height, scale, factor, radius, mip_height);

    // Only the samples the box reads are averaged down, on factor boundaries so
    // every tile sees the same ones.
    const int left = columns.lowest * factor;
    const int top = rows.lowest * factor;
    const RectI area{left, top, std::min((columns.highest + 1) * factor, source.width()) - left,
                     std::min((rows.highest + 1) * factor, source.height()) - top};
    const PixelGrid mip = box_reduced(source, area, factor);

    // Colour is weighed by alpha while filtering, then divided back out, so
    // transparent samples neither darken nor tint what they border.
    struct Weighed {
        float red = 0, green = 0, blue = 0, alpha = 0;

        void add(float weight, const Weighed& other) {
            red += weight * other.red;
            green += weight * other.green;
            blue += weight * other.blue;
            alpha += weight * other.alpha;
        }
    };
    const auto sample_at = [&](int x, int y) {
        const Rgba8 pixel = mip.pixels[grid_index(x, y, mip.width)];
        const float alpha = static_cast<float>(pixel.a) * (1.0f / kChannelMaxFloat);
        return Weighed{static_cast<float>(pixel.r) * alpha, static_cast<float>(pixel.g) * alpha,
                       static_cast<float>(pixel.b) * alpha, alpha};
    };

    std::vector<Weighed> across(static_cast<std::size_t>(mip.height) * static_cast<std::size_t>(out.width));
    parallel_for(static_cast<std::size_t>(mip.height), [&](std::size_t row_index) {
        const int y = static_cast<int>(row_index);
        for (int x = 0; x < out.width; ++x) {
            const auto at = static_cast<std::size_t>(x);
            Weighed sum;
            for (int k = 0; k < columns.count[at]; ++k) {
                const int index = std::clamp(columns.first[at] + k, 0, mip_width - 1) - columns.lowest;
                const float w = columns.weight[columns.offset[at] + static_cast<std::size_t>(k)];
                sum.add(w, sample_at(index, y));
            }
            across[grid_index(x, y, out.width)] = sum;
        }
    });

    const auto byte_of = [](float value) {
        return static_cast<std::uint8_t>(std::lround(std::clamp(value, 0.0f, kChannelMaxFloat)));
    };
    parallel_for(static_cast<std::size_t>(out.height), [&](std::size_t row_index) {
        const int y = static_cast<int>(row_index);
        const auto at = row_index;
        for (int x = 0; x < out.width; ++x) {
            Weighed sum;
            for (int k = 0; k < rows.count[at]; ++k) {
                const int index = std::clamp(rows.first[at] + k, 0, mip_height - 1) - rows.lowest;
                const float w = rows.weight[rows.offset[at] + static_cast<std::size_t>(k)];
                sum.add(w, across[grid_index(x, index, out.width)]);
            }
            Rgba8& pixel = out.pixels[grid_index(x, y, out.width)];
            if (sum.alpha <= 0.0f) continue;
            pixel = Rgba8{byte_of(sum.red / sum.alpha), byte_of(sum.green / sum.alpha),
                          byte_of(sum.blue / sum.alpha), byte_of(sum.alpha * kChannelMaxFloat)};
        }
    });
    return out;
}

PixelGrid sampled(const PixelBuffer& source, DeviceBox box, double scale, int level) {
    PixelGrid out;
    out.width = std::max(0, box.width);
    out.height = std::max(0, box.height);
    out.pixels.assign(static_cast<std::size_t>(out.width) * static_cast<std::size_t>(out.height),
                      kTransparent);
    if (out.pixels.empty() || source.width() <= 0 || source.height() <= 0) return out;

    const int factor = 1 << std::max(0, level);
    const int mip_width = ceil_div(source.width(), factor);
    const int mip_height = ceil_div(source.height(), factor);
    const auto indices = [&](int start, int length, int limit) {
        std::vector<int> result(static_cast<std::size_t>(length));
        for (int i = 0; i < length; ++i) {
            const double centre = (start + i + 0.5) / scale / factor;
            result[static_cast<std::size_t>(i)] = std::clamp(static_cast<int>(std::floor(centre)), 0, limit - 1);
        }
        return result;
    };
    const std::vector<int> columns = indices(box.x, out.width, mip_width);
    const std::vector<int> rows = indices(box.y, out.height, mip_height);

    const int left = columns.front();
    const int top = rows.front();
    const RectI area{left * factor, top * factor,
                     std::min((columns.back() + 1) * factor, source.width()) - left * factor,
                     std::min((rows.back() + 1) * factor, source.height()) - top * factor};
    const PixelGrid mip = factor == 1 ? PixelGrid{} : box_reduced(source, area, factor);

    parallel_for(static_cast<std::size_t>(out.height), [&](std::size_t row_index) {
        const std::size_t base = row_index * static_cast<std::size_t>(out.width);
        const int row = rows[row_index];
        if (factor == 1) {
            const auto line = source.row(row);
            for (int x = 0; x < out.width; ++x)
                out.pixels[base + static_cast<std::size_t>(x)] =
                    line[static_cast<std::size_t>(columns[static_cast<std::size_t>(x)])];
        } else {
            for (int x = 0; x < out.width; ++x)
                out.pixels[base + static_cast<std::size_t>(x)] =
                    mip.pixels[grid_index(columns[static_cast<std::size_t>(x)] - left, row - top, mip.width)];
        }
    });
    return out;
}

}  // namespace lsp
