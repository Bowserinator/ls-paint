#pragma once

// The programs the OpenGL canvas draws with, without the version line, which
// depends on the kind of context. Every one is drawn as a rectangle of the
// target picture, so they share one vertex stage.
namespace lsp::gl_shaders {

inline constexpr const char* kVertex = R"(uniform ivec4 u_rect;
uniform ivec2 u_target;
void main() {
    vec2 corner = vec2(float(gl_VertexID & 1), float(gl_VertexID >> 1));
    vec2 pixel = vec2(u_rect.xy) + corner * vec2(u_rect.zw);
    gl_Position = vec4(pixel / vec2(u_target) * 2.0 - 1.0, 0.0, 1.0);
}
)";

// The stamp's own vertex stage. A hard tip's stamps never depend on one another,
// so a batch of them is drawn as instances, each with its own area and centre.
inline constexpr int kStampBatch = 64;
inline constexpr const char* kStampVertex = R"(uniform ivec4 u_rect;
uniform ivec2 u_target;
uniform int u_instanced;
uniform ivec4 u_areas[64];
uniform ivec4 u_centers[64];
flat out ivec2 v_twice_center;
void main() {
    ivec4 rect = u_instanced != 0 ? u_areas[gl_InstanceID] : u_rect;
    v_twice_center = u_instanced != 0 ? u_centers[gl_InstanceID].xy : ivec2(0);
    vec2 corner = vec2(float(gl_VertexID & 1), float(gl_VertexID >> 1));
    vec2 pixel = vec2(rect.xy) + corner * vec2(rect.zw);
    gl_Position = vec4(pixel / vec2(u_target) * 2.0 - 1.0, 0.0, 1.0);
}
)";

// One stamp of the brush. The ink at each pixel is worked out the way the
// processor does it, and the result is blended with the picture as it stood
// before the stamp, which is held in u_before.
inline constexpr const char* kStamp = R"(uniform int u_kind;      // 0 plain, 1 blur, 2 liquify
uniform int u_hard;      // a hard tip: the edge is judged in whole numbers
uniform int u_reads;     // whether the picture under the stamp is needed
uniform int u_pass;      // 0 paints, 1 records the ink laid
uniform int u_clipped;
uniform int u_shape;     // 0 round, 1 square
uniform int u_deposit;   // 0 smooth, 1 spray, 2 waxy, 3 graphite
uniform int u_follows;
uniform int u_flat;
uniform int u_blend;     // 0 normal, 1 multiply, 2 erase
uniform float u_feather;
uniform float u_coverage;
uniform float u_alpha;
uniform float u_grain;
uniform float u_density;
uniform float u_bristle;
uniform float u_ragged;
uniform float u_tint;
uniform float u_wet_edge;

uniform int u_size;
uniform vec2 u_center;
uniform float u_radius;
uniform float u_cos;
uniform float u_sin;
uniform float u_nib;
uniform float u_path;
uniform float u_bristle_width;
uniform int u_seed;
uniform int u_salt;
uniform vec4 u_paint;    // in bytes
uniform vec2 u_push;
uniform ivec2 u_before_origin;
uniform ivec2 u_before_size;

flat in ivec2 v_twice_center;
uniform sampler2D u_clip;
uniform sampler2D u_before;
uniform sampler2D u_blurred;
uniform sampler2D u_laid;
out vec4 result;

const float kPi = 3.14159265358979;

uint hash3(uint a, uint b, uint c) {
    uint h = a * 374761393u + b * 668265263u + c * 2246822519u;
    h = (h ^ (h >> 13)) * 1274126177u;
    h ^= h >> 16;
    return h;
}

float unit_hash(int a, int b, uint c) {
    return float(hash3(uint(a), uint(b), c) & 0xFFFFu) / 65535.0;
}

float smooth_unit(float t) {
    t = clamp(t, 0.0, 1.0);
    return t * t * (3.0 - 2.0 * t);
}

float value_noise(float x, float y, uint seed) {
    float fx = floor(x);
    float fy = floor(y);
    int ix = int(fx);
    int iy = int(fy);
    float tx = smooth_unit(x - fx);
    float ty = smooth_unit(y - fy);
    float top = mix(unit_hash(ix, iy, seed), unit_hash(ix + 1, iy, seed), tx);
    float bottom = mix(unit_hash(ix, iy + 1, seed), unit_hash(ix + 1, iy + 1, seed), tx);
    return mix(top, bottom, ty);
}

float paper_tooth(ivec2 p) {
    float fx = float(p.x) + 0.5;
    float fy = float(p.y) + 0.5;
    float noise = 0.5 * value_noise(fx / 1.5, fy / 1.5, 11u) +
                  0.3 * value_noise(fx / 3.5, fy / 3.5, 23u) +
                  0.2 * value_noise(fx / 9.0, fy / 9.0, 37u);
    return clamp((noise - 0.5) * 2.2 + 0.5, 0.0, 1.0);
}

float bristle_wave(int bristle, float along_stroke, uint seed, float scale, uint salt) {
    float position = along_stroke / scale;
    float cell = floor(position);
    int index = int(cell);
    return mix(unit_hash(bristle, index, seed ^ salt), unit_hash(bristle, index + 1, seed ^ salt),
               smooth_unit(position - cell));
}

float bristle_level(int bristle, float along_stroke, uint seed) {
    return sqrt(0.65 * bristle_wave(bristle, along_stroke, seed, 14.0, 0x51u) +
                0.35 * bristle_wave(bristle, along_stroke, seed, 5.0, 0xA7u));
}

float byte_round(float unit) {
    return floor(clamp(unit, 0.0, 1.0) * 255.0 + 0.5);
}

// x is the ink, y the shade.
vec2 ink_at(float dx, float dy, ivec2 p) {
    float along = dx * u_cos + dy * u_sin;
    float across = -dx * u_sin + dy * u_cos;
    float reach_radius = u_radius + u_feather;

    float limit = u_nib;
    int bristle = 0;
    uint seed = uint(u_seed);
    if (u_follows != 0) {
        bristle = int(floor(along / u_bristle_width));
        limit *= 1.0 - u_ragged * unit_hash(bristle, 0, seed);
    }
    float reach = u_shape == 1 ? max(abs(along), abs(across) / limit) / reach_radius
                               : length(vec2(along, across / limit)) / reach_radius;
    if (reach > 1.0) return vec2(0.0);

    float solid = clamp(u_coverage, 0.0, 1.0);
    float fade = reach <= solid ? 0.0 : (reach - solid) / (1.0 - solid);

    float ink = 0.0;
    float shade = 0.0;
    if (u_deposit == 0) {
        ink = u_alpha * (1.0 - fade);
    } else if (u_deposit == 1) {
        float chance = u_density * (1.0 - reach) * (1.0 - reach);
        ink = unit_hash(p.x, p.y, uint(u_salt)) < chance ? u_alpha : 0.0;
    } else if (u_deposit == 2) {
        float tooth = paper_tooth(p);
        float rough = reach + (tooth - 0.5) * 0.3;
        if (rough > 1.0) return vec2(0.0);
        float pressure = u_coverage * (1.0 - 0.45 * rough * rough) - u_grain * tooth * 0.7;
        ink = u_alpha * smooth_unit(pressure / 0.3);
    } else {
        float edge = 0.5 + 0.5 * cos(kPi * fade);
        float tooth = paper_tooth(p);
        ink = u_alpha * edge * (1.0 - u_grain * (1.0 - tooth));
    }

    if (u_follows != 0 && u_bristle > 0.0) {
        float level = bristle_level(bristle, u_path - across, seed);
        ink *= 1.0 - u_bristle * (1.0 - level) * (1.0 - level);
        shade = (level - 0.5) * u_tint;
    }
    if (u_wet_edge > 0.0) {
        float rim = smooth_unit((abs(along) / reach_radius - 0.7) / 0.3);
        ink = min(1.0, ink * (1.0 + u_wet_edge * rim));
    }
    return vec2(ink, shade);
}

vec4 blend_pixels(vec4 base, vec4 top, float opacity) {
    float top_alpha = top.a * opacity;
    if (u_blend == 2) {
        float kept = base.a * (1.0 - top_alpha);
        return kept <= 0.0 ? vec4(0.0) : vec4(base.rgb, kept);
    }
    float out_alpha = top_alpha + base.a * (1.0 - top_alpha);
    if (out_alpha <= 0.0) return vec4(0.0);
    vec3 mixed = u_blend == 1 ? base.rgb * top.rgb : top.rgb;
    vec3 color = ((1.0 - top_alpha) * base.a * base.rgb +
                  top_alpha * ((1.0 - base.a) * top.rgb + base.a * mixed)) / out_alpha;
    return vec4(color, out_alpha);
}

vec4 warped(vec2 position) {
    float fx = clamp(position.x - 0.5, 0.0, float(u_before_size.x - 1));
    float fy = clamp(position.y - 0.5, 0.0, float(u_before_size.y - 1));
    int x0 = int(floor(fx));
    int y0 = int(floor(fy));
    int x1 = min(x0 + 1, u_before_size.x - 1);
    int y1 = min(y0 + 1, u_before_size.y - 1);
    float tx = fx - float(x0);
    float ty = fy - float(y0);
    ivec2 taps[4] = ivec2[4](ivec2(x0, y0), ivec2(x1, y0), ivec2(x0, y1), ivec2(x1, y1));
    float weights[4] = float[4]((1.0 - tx) * (1.0 - ty), tx * (1.0 - ty), (1.0 - tx) * ty, tx * ty);
    vec3 sum = vec3(0.0);
    float alpha = 0.0;
    for (int i = 0; i < 4; ++i) {
        vec4 tap = texelFetch(u_before, taps[i], 0);
        sum += weights[i] * tap.rgb * 255.0 * tap.a;
        alpha += weights[i] * tap.a;
    }
    if (alpha <= 0.0) return vec4(0.0);
    vec3 color = floor(clamp(sum / alpha + 0.5, 0.0, 255.0)) / 255.0;
    return vec4(color, floor(clamp(alpha * 255.0 + 0.5, 0.0, 255.0)) / 255.0);
}

void main() {
    ivec2 pixel = ivec2(gl_FragCoord.xy);
    if (u_clipped != 0 && texelFetch(u_clip, pixel, 0).a < 0.5) discard;

    float ink = 1.0;
    float shade = 0.0;
    if (u_hard != 0) {
        ivec2 offset = pixel * 2 + 1 - v_twice_center;
        bool inside = u_shape != 0 ? max(abs(offset.x), abs(offset.y)) <= u_size
                                   : offset.x * offset.x + offset.y * offset.y <= u_size * u_size;
        if (!inside) discard;
    } else {
        vec2 sampled = ink_at(float(pixel.x) + 0.5 - u_center.x, float(pixel.y) + 0.5 - u_center.y, pixel);
        ink = sampled.x;
        shade = sampled.y;
        if (ink <= 0.0) discard;
    }

    if (u_flat != 0) {
        int wanted = int(byte_round(ink));
        if (u_pass == 1) {
            result = vec4(float(wanted) / 255.0, 0.0, 0.0, 0.0);
            return;
        }
        int laid = int(byte_round(texelFetch(u_laid, pixel, 0).r));
        if (wanted <= laid) discard;
        float before = float(laid) / 255.0;
        ink = (float(wanted) / 255.0 - before) / (1.0 - before);
    } else if (u_pass == 1) {
        discard;
    }

    vec4 color = u_paint / 255.0;
    if (shade != 0.0) color.rgb = clamp(floor(clamp(color.rgb + shade, 0.0, 1.0) * 255.0 + 0.5) / 255.0, 0.0, 1.0);
    ivec2 local = pixel - u_before_origin;
    if (u_kind == 2) {
        result = warped(vec2(float(local.x) + 0.5 - u_push.x * ink, float(local.y) + 0.5 - u_push.y * ink));
        return;
    }
    if (u_kind == 1) color = texelFetch(u_blurred, pixel, 0);
    if (ink >= 1.0 && u_blend != 2) {
        result = color;
        return;
    }
    vec4 base = u_reads != 0 ? texelFetch(u_before, local, 0) : vec4(0.0);
    vec4 blended = blend_pixels(base, color, ink);
    result = vec4(floor(blended.rgb * 255.0 + 0.5) / 255.0, floor(blended.a * 255.0 + 0.5) / 255.0);
}
)";

// One box pass of the blur along a line of pixels, in whole numbers so the
// outcome is the processor's. The picture is held with its colour weighted by
// its alpha from the first pass until the last.
inline constexpr const char* kBlurPass = R"(uniform sampler2D u_source;
uniform ivec2 u_source_origin;
uniform ivec2 u_output_origin;
uniform ivec2 u_window;
uniform ivec2 u_direction;
uniform int u_radius;
uniform int u_first;
uniform int u_last;
out vec4 result;

ivec4 tap(ivec2 at) {
    ivec4 value = ivec4(texelFetch(u_source, at + u_source_origin, 0) * 255.0 + 0.5);
    if (u_first != 0) value.rgb = value.rgb * value.a / 255;
    return value;
}

void main() {
    ivec2 local = ivec2(gl_FragCoord.xy) - u_output_origin;
    int along = u_direction.x != 0 ? local.x : local.y;
    int extent = u_direction.x != 0 ? u_window.x : u_window.y;
    ivec4 sum = ivec4(0);
    int span = 1;
    if (extent < 2) {
        sum = tap(local);
    } else {
        span = 2 * u_radius + 1;
        for (int i = -u_radius; i <= u_radius; ++i) {
            int index = clamp(along + i, 0, extent - 1);
            sum += tap(u_direction.x != 0 ? ivec2(index, local.y) : ivec2(local.x, index));
        }
    }
    ivec4 value = sum / span;
    if (u_last != 0) {
        if (value.a == 0) {
            value = ivec4(0);
        } else {
            value.rgb = min(value.rgb * 255 / value.a, ivec3(255));
        }
    }
    result = vec4(value) / 255.0;
}
)";

// The pixels a flood fill can cover: the colour of the seed, inside the
// selection. Green marks the seed.
inline constexpr const char* kFillInit = R"(uniform sampler2D u_canvas;
uniform sampler2D u_clip;
uniform ivec4 u_replaced;   // the colour to replace, in bytes
uniform ivec2 u_seed;
uniform int u_clipped;
out vec4 result;
void main() {
    ivec2 pixel = ivec2(gl_FragCoord.xy);
    ivec4 value = ivec4(texelFetch(u_canvas, pixel, 0) * 255.0 + 0.5);
    bool fillable = value == u_replaced;
    if (fillable && u_clipped != 0 && texelFetch(u_clip, pixel, 0).a < 0.5) fillable = false;
    bool seed = fillable && pixel == u_seed;
    result = vec4(fillable ? 1.0 : 0.0, seed ? 1.0 : 0.0, 0.0, 0.0);
}
)";

// Starts a scan along rows or columns from what is filled so far. Red and
// green hold the scan that runs towards higher positions, blue and alpha the
// one that runs towards lower ones: red says every pixel of the stretch is
// open, green that a filled pixel reaches this one through open pixels.
inline constexpr const char* kFillScanStart = R"(uniform sampler2D u_base;
out vec4 result;
void main() {
    vec4 value = texelFetch(u_base, ivec2(gl_FragCoord.xy), 0);
    float fillable = value.r;
    float filled = value.g * value.r;
    result = vec4(fillable, filled, fillable, filled);
}
)";

// Doubles the stretch each scan looks along.
inline constexpr const char* kFillScanStep = R"(uniform sampler2D u_scan;
uniform ivec2 u_size;
uniform ivec2 u_step;
out vec4 result;
vec4 at(ivec2 pixel) {
    if (pixel.x < 0 || pixel.y < 0 || pixel.x >= u_size.x || pixel.y >= u_size.y) return vec4(0.0);
    return texelFetch(u_scan, pixel, 0);
}
void main() {
    ivec2 pixel = ivec2(gl_FragCoord.xy);
    vec4 here = at(pixel);
    vec4 before = at(pixel - u_step);
    vec4 after = at(pixel + u_step);
    float open_up = here.r * before.r;
    float fill_up = max(here.g, here.r * before.g);
    float open_down = here.b * after.b;
    float fill_down = max(here.a, here.b * after.a);
    result = vec4(open_up, fill_up, open_down, fill_down);
}
)";

// Writes what a scan reached back to the picture of what is filled.
inline constexpr const char* kFillMerge = R"(uniform sampler2D u_base;
uniform sampler2D u_scan;
out vec4 result;
void main() {
    ivec2 pixel = ivec2(gl_FragCoord.xy);
    vec4 base = texelFetch(u_base, pixel, 0);
    vec4 scan = texelFetch(u_scan, pixel, 0);
    result = vec4(base.r, max(scan.g, scan.a), 0.0, 0.0);
}
)";

// Lets a pixel through where two pictures of what is filled differ.
inline constexpr const char* kFillDiff = R"(uniform sampler2D u_a;
uniform sampler2D u_b;
out vec4 result;
void main() {
    ivec2 pixel = ivec2(gl_FragCoord.xy);
    if (texelFetch(u_a, pixel, 0).g == texelFetch(u_b, pixel, 0).g) discard;
    result = vec4(1.0);
}
)";

// For each row, the first and the last filled pixel, each as two bytes.
inline constexpr const char* kFillExtent = R"(uniform sampler2D u_base;
uniform int u_width;
out vec4 result;
void main() {
    int y = int(gl_FragCoord.y);
    int first = -1;
    int last = -1;
    for (int x = 0; x < u_width; ++x) {
        if (texelFetch(u_base, ivec2(x, y), 0).g > 0.5) {
            if (first < 0) first = x;
            last = x;
        }
    }
    int a = first + 1;
    int b = last + 1;
    result = vec4(float(a & 255), float(a >> 8), float(b & 255), float(b >> 8)) / 255.0;
}
)";

// Lays the colour over what a flood fill reached.
inline constexpr const char* kFillPaint = R"(uniform sampler2D u_base;
uniform vec4 u_color;
out vec4 result;
void main() {
    if (texelFetch(u_base, ivec2(gl_FragCoord.xy), 0).g < 0.5) discard;
    result = u_color;
}
)";

// The canvas with the floating contents over it: the colour left behind where
// they were lifted from, then the contents themselves where their mask holds.
inline constexpr const char* kCompose = R"(uniform sampler2D u_canvas;
uniform sampler2D u_content;
uniform sampler2D u_mask;
uniform sampler2D u_origin_mask;
uniform ivec4 u_position;
uniform ivec4 u_origin;
uniform vec4 u_fill;
uniform int u_has_origin;
uniform ivec4 u_transparent;   // the colour left out, and in w whether there is one
out vec4 result;

bool within(ivec2 at, ivec4 rect) {
    return at.x >= 0 && at.y >= 0 && at.x < rect.z && at.y < rect.w;
}

void main() {
    ivec2 pixel = ivec2(gl_FragCoord.xy);
    vec4 shown = texelFetch(u_canvas, pixel, 0);
    ivec2 lifted = pixel - u_origin.xy;
    if (u_has_origin != 0 && within(lifted, u_origin) && texelFetch(u_origin_mask, lifted, 0).a > 0.5)
        shown = u_fill;
    ivec2 placed = pixel - u_position.xy;
    if (within(placed, u_position) && texelFetch(u_mask, placed, 0).a > 0.5) {
        vec4 block = texelFetch(u_content, placed, 0);
        bool see_through = u_transparent.w != 0 &&
                           (block.a == 0.0 || ivec3(block.rgb * 255.0 + 0.5) == u_transparent.xyz);
        if (!see_through && block.a > 0.0) {
            if (block.a >= 1.0) {
                shown = block;
            } else {
                float covered = block.a + shown.a * (1.0 - block.a);
                vec3 color = (block.rgb * block.a + shown.rgb * shown.a * (1.0 - block.a)) / covered;
                shown = vec4(color, covered);
            }
        }
    }
    result = shown;
}
)";

// Averages blocks of `u_factor` pixels a side, each pixel weighing its colour by
// its alpha, in the whole numbers the processor uses.
inline constexpr const char* kReduce = R"(uniform sampler2D u_source;
uniform ivec4 u_area;
uniform int u_factor;
uniform int u_premultiply;
out vec4 result;
void main() {
    ivec2 cell = ivec2(gl_FragCoord.xy);
    ivec2 from = cell * u_factor;
    ivec2 to = min(from + u_factor, u_area.zw);
    uint red = 0u, green = 0u, blue = 0u, alpha = 0u, count = 0u;
    for (int y = from.y; y < to.y; ++y) {
        for (int x = from.x; x < to.x; ++x) {
            ivec4 pixel = ivec4(texelFetch(u_source, u_area.xy + ivec2(x, y), 0) * 255.0 + 0.5);
            red += uint(pixel.r * pixel.a);
            green += uint(pixel.g * pixel.a);
            blue += uint(pixel.b * pixel.a);
            alpha += uint(pixel.a);
            ++count;
        }
    }
    if (u_premultiply != 0) {
        uint whole = 255u * count;
        uint half_whole = whole / 2u;
        result = vec4(uvec4((red + half_whole) / whole, (green + half_whole) / whole, (blue + half_whole) / whole,
                            (alpha + count / 2u) / count) & 255u) / 255.0;
        return;
    }
    uint half_alpha = alpha / 2u;
    uvec4 value = uvec4(alpha == 0u ? 0u : (red + half_alpha) / alpha,
                        alpha == 0u ? 0u : (green + half_alpha) / alpha,
                        alpha == 0u ? 0u : (blue + half_alpha) / alpha,
                        (alpha + count / 2u) / count);
    result = vec4(value & 255u) / 255.0;
}
)";

}  // namespace lsp::gl_shaders
