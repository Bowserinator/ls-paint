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
uniform ivec2 u_target_origin;
uniform int u_instanced;
uniform ivec4 u_areas[64];
uniform ivec4 u_centers[64];
flat out ivec2 v_twice_center;
void main() {
    ivec4 rect = u_instanced != 0 ? u_areas[gl_InstanceID] : u_rect;
    v_twice_center = u_instanced != 0 ? u_centers[gl_InstanceID].xy : ivec2(0);
    vec2 corner = vec2(float(gl_VertexID & 1), float(gl_VertexID >> 1));
    vec2 pixel = vec2(rect.xy - u_target_origin) + corner * vec2(rect.zw);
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
uniform int u_limited;   // whether only pixels of u_only_over take ink
uniform ivec4 u_only_over;  // in bytes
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
uniform ivec2 u_target_origin;
uniform ivec2 u_clip_origin;
uniform ivec2 u_clip_size;
uniform ivec2 u_before_origin;
uniform ivec2 u_before_size;
uniform ivec2 u_blurred_origin;
uniform ivec2 u_laid_origin;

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
    ivec2 pixel = ivec2(gl_FragCoord.xy) + u_target_origin;
    if (u_clipped != 0) {
        ivec2 clip_at = pixel - u_clip_origin;
        if (clip_at.x < 0 || clip_at.y < 0 || clip_at.x >= u_clip_size.x || clip_at.y >= u_clip_size.y ||
            texelFetch(u_clip, clip_at, 0).r <= 0.0)
            discard;
    }
    if (u_limited != 0) {
        vec4 under = texelFetch(u_before, pixel - u_before_origin, 0);
        if (ivec4(floor(under * 255.0 + 0.5)) != u_only_over) discard;
    }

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
        int laid = int(byte_round(texelFetch(u_laid, pixel - u_laid_origin, 0).r));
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
    if (u_kind == 1) color = texelFetch(u_blurred, pixel - u_blurred_origin, 0);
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
uniform ivec2 u_origin;
uniform ivec2 u_clip_origin;
uniform ivec2 u_clip_size;
uniform int u_clipped;
out vec4 result;
void main() {
    ivec2 pixel = ivec2(gl_FragCoord.xy) + u_origin;
    ivec4 value = ivec4(texelFetch(u_canvas, pixel, 0) * 255.0 + 0.5);
    bool fillable = value == u_replaced;
    if (fillable && u_clipped != 0) {
        ivec2 clip_at = pixel - u_clip_origin;
        if (clip_at.x < 0 || clip_at.y < 0 || clip_at.x >= u_clip_size.x || clip_at.y >= u_clip_size.y ||
            texelFetch(u_clip, clip_at, 0).r <= 0.0)
            fillable = false;
    }
    bool seed = fillable && pixel == u_seed;
    result = vec4(fillable ? 1.0 : 0.0, seed ? 1.0 : 0.0, 0.0, 0.0);
}
)";

// Starts a radix-4 scan along rows or columns from what is filled so far. Red
// and green hold the scan towards higher positions, blue and alpha towards lower
// ones: red says every pixel of the stretch is open, green that a filled pixel
// reaches this one through open pixels.
inline constexpr const char* kFillScanStart = R"(uniform sampler2D u_base;
uniform ivec2 u_size;
uniform ivec2 u_dir;
out vec4 result;

vec2 base_at(ivec2 pixel) {
    if (pixel.x < 0 || pixel.y < 0 || pixel.x >= u_size.x || pixel.y >= u_size.y) return vec2(0.0);
    return texelFetch(u_base, pixel, 0).rg;
}

void main() {
    ivec2 pixel = ivec2(gl_FragCoord.xy);
    vec2 v0 = base_at(pixel);
    vec2 v1 = base_at(pixel - u_dir);
    vec2 v2 = base_at(pixel - 2 * u_dir);
    vec2 v3 = base_at(pixel - 3 * u_dir);
    vec2 w1 = base_at(pixel + u_dir);
    vec2 w2 = base_at(pixel + 2 * u_dir);
    vec2 w3 = base_at(pixel + 3 * u_dir);

    float o0 = v0.r;
    float o1 = o0 * v1.r;
    float o2 = o1 * v2.r;
    float open_up = o2 * v3.r;
    float fill_up = max(max(o0 * v0.g, o1 * v1.g), max(o2 * v2.g, open_up * v3.g));

    float d0 = v0.r;
    float d1 = d0 * w1.r;
    float d2 = d1 * w2.r;
    float open_down = d2 * w3.r;
    float fill_down = max(max(d0 * v0.g, d1 * w1.g), max(d2 * w2.g, open_down * w3.g));

    result = vec4(open_up, fill_up, open_down, fill_down);
}
)";

// Quadruples the stretch each scan looks along.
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
    vec4 h = at(pixel);
    vec4 b1 = at(pixel - u_step);
    vec4 b2 = at(pixel - 2 * u_step);
    vec4 b3 = at(pixel - 3 * u_step);
    vec4 a1 = at(pixel + u_step);
    vec4 a2 = at(pixel + 2 * u_step);
    vec4 a3 = at(pixel + 3 * u_step);

    float o0 = h.r;
    float o1 = o0 * b1.r;
    float o2 = o1 * b2.r;
    float open_up = o2 * b3.r;
    float fill_up = max(max(h.g, o0 * b1.g), max(o1 * b2.g, o2 * b3.g));

    float d0 = h.b;
    float d1 = d0 * a1.b;
    float d2 = d1 * a2.b;
    float open_down = d2 * a3.b;
    float fill_down = max(max(h.a, d0 * a1.a), max(d1 * a2.a, d2 * a3.a));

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

// For each 64-pixel block of a row, the first and last filled offset (+1, 0 if empty).
inline constexpr const char* kFillExtentBlocks = R"(uniform sampler2D u_base;
uniform int u_width;
out vec4 result;
void main() {
    int bx = int(gl_FragCoord.x);
    int y = int(gl_FragCoord.y);
    int x0 = bx * 64;
    int x1 = min(x0 + 64, u_width);
    int first = -1;
    int last = -1;
    for (int x = x0; x < x1; ++x) {
        if (texelFetch(u_base, ivec2(x, y), 0).g > 0.5) {
            if (first < 0) first = x - x0;
            last = x - x0;
        }
    }
    result = vec4(float(first + 1), float(last + 1), 0.0, 0.0) / 255.0;
}
)";

// For each row, the first and the last filled pixel, each as two bytes.
inline constexpr const char* kFillExtent = R"(uniform sampler2D u_blocks;
uniform int u_blocks_count;
out vec4 result;
void main() {
    int y = int(gl_FragCoord.y);
    int first = -1;
    int last = -1;
    for (int bx = 0; bx < u_blocks_count; ++bx) {
        ivec2 v = ivec2(texelFetch(u_blocks, ivec2(bx, y), 0).rg * 255.0 + 0.5);
        if (v.g > 0) {
            int f = bx * 64 + v.r - 1;
            int l = bx * 64 + v.g - 1;
            if (first < 0) first = f;
            last = l;
        }
    }
    int a = first + 1;
    int b = last + 1;
    result = vec4(float(a & 255), float(a >> 8), float(b & 255), float(b >> 8)) / 255.0;
}
)";

// Lays the colour over what a flood fill reached.
inline constexpr const char* kFillPaint = R"(uniform sampler2D u_base;
uniform ivec2 u_origin;
uniform vec4 u_color;
out vec4 result;
void main() {
    if (texelFetch(u_base, ivec2(gl_FragCoord.xy) - u_origin, 0).g < 0.5) discard;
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
uniform ivec2 u_content_size;  // of the content and its mask, which are stretched to u_position
uniform ivec4 u_origin;
uniform vec4 u_fill;
uniform int u_has_origin;
uniform ivec4 u_transparent;   // the colour left out, and in w whether there is one
uniform int u_turned;          // whether the content is turned to fill u_position
uniform vec2 u_turn;           // the turn's cosine and sine
out vec4 result;

bool within(ivec2 at, ivec4 rect) {
    return at.x >= 0 && at.y >= 0 && at.x < rect.z && at.y < rect.w;
}

void main() {
    ivec2 pixel = ivec2(gl_FragCoord.xy);
    vec4 shown = texelFetch(u_canvas, pixel, 0);
    ivec2 lifted = pixel - u_origin.xy;
    if (u_has_origin != 0 && within(lifted, u_origin) && texelFetch(u_origin_mask, lifted, 0).r > 0.0)
        shown = u_fill;
    ivec2 placed = pixel - u_position.xy;
    bool inside = within(placed, u_position);
    if (inside && u_turned != 0) {
        // Back from a turned pixel to the pixel its centre came from.
        vec2 d = vec2(placed) + 0.5 - vec2(u_position.zw) / 2.0;
        vec2 from = vec2(d.x * u_turn.x + d.y * u_turn.y, -d.x * u_turn.y + d.y * u_turn.x) +
                    vec2(u_content_size) / 2.0;
        placed = ivec2(floor(from));
        inside = within(placed, ivec4(0, 0, u_content_size));
    } else if (inside) {
        // The same cell a rescale of the contents to u_position would copy.
        placed = placed * u_content_size / u_position.zw;
    }
    if (inside && texelFetch(u_mask, placed, 0).r > 0.0) {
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

// The rectangles of flat art, drawn as instances.
inline constexpr int kArtBatch = 128;
inline constexpr const char* kArtVertex = R"(uniform ivec4 u_rects[128];
uniform ivec2 u_origin;
uniform ivec2 u_target;
void main() {
    ivec4 rect = u_rects[gl_InstanceID];
    vec2 corner = vec2(float(gl_VertexID & 1), float(gl_VertexID >> 1));
    vec2 pixel = vec2(rect.xy - u_origin) + corner * vec2(rect.zw);
    gl_Position = vec4(pixel / vec2(u_target) * 2.0 - 1.0, 0.0, 1.0);
}
)";

// One flat color, kept back where the selection does not hold.
inline constexpr const char* kArtRect = R"(uniform vec4 u_color;   // in bytes
uniform sampler2D u_clip;
uniform int u_clipped;
uniform ivec2 u_origin;
uniform ivec2 u_clip_origin;
uniform ivec2 u_clip_size;
out vec4 result;
void main() {
    ivec2 pixel = ivec2(gl_FragCoord.xy);
    if (u_clipped != 0) {
        ivec2 clip_at = pixel + u_origin - u_clip_origin;
        if (clip_at.x < 0 || clip_at.y < 0 || clip_at.x >= u_clip_size.x || clip_at.y >= u_clip_size.y ||
            texelFetch(u_clip, clip_at, 0).r <= 0.0)
            discard;
    }
    result = u_color / 255.0;
}
)";

// Closes the one-pixel gaps between two flat colors: a pixel of neither that
// has one of them within reach on one side and the other on the opposite side
// takes the first.
inline constexpr const char* kArtRepair = R"(uniform sampler2D u_layer;
uniform sampler2D u_clip;
uniform int u_clipped;
uniform ivec2 u_origin;   // of the layer on the canvas
uniform ivec2 u_clip_origin;
uniform ivec2 u_clip_size;
uniform ivec4 u_area;     // where the repair works, in the layer
uniform ivec4 u_fill;     // the colors, in bytes
uniform ivec4 u_outline;
uniform int u_reach;      // how far from a pixel the colors are looked for
out vec4 result;

ivec4 value_at(ivec2 pixel) {
    return ivec4(texelFetch(u_layer, pixel, 0) * 255.0 + 0.5);
}

void main() {
    ivec2 pixel = ivec2(gl_FragCoord.xy);
    vec4 here = texelFetch(u_layer, pixel, 0);
    result = here;
    ivec4 value = ivec4(here * 255.0 + 0.5);
    if (value == u_fill || value == u_outline) return;
    ivec2 low = u_area.xy;
    ivec2 high = u_area.xy + u_area.zw;
    if (pixel.x < low.x || pixel.y < low.y || pixel.x >= high.x || pixel.y >= high.y) return;
    if (u_clipped != 0) {
        ivec2 clip_at = pixel + u_origin - u_clip_origin;
        if (clip_at.x < 0 || clip_at.y < 0 || clip_at.x >= u_clip_size.x || clip_at.y >= u_clip_size.y ||
            texelFetch(u_clip, clip_at, 0).r <= 0.0)
            return;
    }

    bool left_fill = false, left_outline = false, right_fill = false, right_outline = false;
    bool up_fill = false, up_outline = false, down_fill = false, down_outline = false;
    for (int distance = 1; distance <= u_reach; ++distance) {
        if (pixel.x - distance >= low.x) {
            ivec4 seen = value_at(pixel + ivec2(-distance, 0));
            left_fill = left_fill || seen == u_fill;
            left_outline = left_outline || seen == u_outline;
        }
        if (pixel.x + distance < high.x) {
            ivec4 seen = value_at(pixel + ivec2(distance, 0));
            right_fill = right_fill || seen == u_fill;
            right_outline = right_outline || seen == u_outline;
        }
        if (pixel.y - distance >= low.y) {
            ivec4 seen = value_at(pixel + ivec2(0, -distance));
            up_fill = up_fill || seen == u_fill;
            up_outline = up_outline || seen == u_outline;
        }
        if (pixel.y + distance < high.y) {
            ivec4 seen = value_at(pixel + ivec2(0, distance));
            down_fill = down_fill || seen == u_fill;
            down_outline = down_outline || seen == u_outline;
        }
    }
    bool sideways = (left_fill && right_outline) || (left_outline && right_fill);
    bool upright = (up_fill && down_outline) || (up_outline && down_fill);
    if (sideways || upright) result = vec4(u_fill) / 255.0;
}
)";

// Lays a picture of flat art over the canvas wherever it has anything.
inline constexpr const char* kArtCompose = R"(uniform sampler2D u_layer;
uniform ivec2 u_origin;
out vec4 result;
void main() {
    vec4 value = texelFetch(u_layer, ivec2(gl_FragCoord.xy) - u_origin, 0);
    if (value.a <= 0.0) discard;
    result = value;
}
)";

// Lays a picture of flat art over the canvas at a given opacity, where the
// picture has anything. `u_before` is the canvas as it was.
inline constexpr const char* kArtBlend = R"(uniform sampler2D u_layer;
uniform sampler2D u_before;
uniform ivec2 u_origin;
uniform float u_opacity;
out vec4 result;
void main() {
    ivec2 at = ivec2(gl_FragCoord.xy) - u_origin;
    vec4 top = texelFetch(u_layer, at, 0);
    if (top.a <= 0.0) discard;
    vec4 base = texelFetch(u_before, at, 0);
    float top_alpha = top.a * u_opacity;
    float alpha = top_alpha + base.a * (1.0 - top_alpha);
    if (alpha <= 0.0) {
        result = vec4(0.0);
        return;
    }
    vec3 color = ((1.0 - top_alpha) * base.a * base.rgb + top_alpha * top.rgb) / alpha;
    result = vec4(color, alpha);
}
)";

// Renders a diagonal hatched brush pattern inside a mask texture.
inline constexpr const char* kArtPattern = R"(uniform int u_shape;
uniform int u_deposit;
uniform int u_follows;
uniform int u_blend;
uniform float u_feather;
uniform float u_coverage;
uniform float u_alpha;
uniform float u_grain;
uniform float u_bristle;
uniform float u_ragged;
uniform float u_tint;
uniform float u_wet_edge;

uniform int u_size;
uniform float u_nib;
uniform float u_stamp_step;
uniform float u_line_step;
uniform ivec4 u_box;
uniform vec4 u_paint;
uniform ivec2 u_origin;
uniform ivec2 u_mask_origin;
uniform ivec2 u_mask_size;
uniform int u_has_before;

uniform sampler2D u_mask;
uniform sampler2D u_before;
out vec4 result;

const float kPi = 3.14159265358979;
const float kSqrt2 = 1.4142135623730951;
const float kInvSqrt2 = 0.7071067811865475;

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

vec2 ink_at(float dx, float dy, ivec2 p, float path, uint seed, float cos_a, float sin_a, float nib, float radius) {
    float along = dx * cos_a + dy * sin_a;
    float across = -dx * sin_a + dy * cos_a;
    float reach_radius = radius + u_feather;

    float limit = nib;
    int bristle = 0;
    float bristle_width = clamp(float(u_size) / 24.0, 1.0, 3.0);
    if (u_follows != 0) {
        bristle = int(floor(along / bristle_width));
        limit *= 1.0 - u_ragged * unit_hash(bristle, 0, seed);
    }
    float reach = u_shape == 1 ? max(abs(along), abs(across) / limit) / reach_radius
                               : length(vec2(along, across / limit)) / reach_radius;
    if (reach > 1.0) return vec2(0.0);

    float solid = clamp(u_coverage, 0.0, 1.0);
    float fade = reach <= solid ? 0.0 : (reach - solid) / max(1e-6, 1.0 - solid);

    float ink = 0.0;
    float shade = 0.0;
    if (u_deposit == 0) {
        ink = u_alpha * (1.0 - fade);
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
        float level = bristle_level(bristle, path - across, seed);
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
    if (top_alpha <= 0.0) return base;
    float out_alpha = top_alpha + base.a * (1.0 - top_alpha);
    if (out_alpha <= 0.0) return vec4(0.0);
    vec3 mixed = u_blend == 1 ? base.rgb * top.rgb : top.rgb;
    vec3 color = ((1.0 - top_alpha) * base.a * base.rgb +
                  top_alpha * ((1.0 - base.a) * top.rgb + base.a * mixed)) / out_alpha;
    return vec4(floor(color * 255.0 + 0.5) / 255.0, floor(out_alpha * 255.0 + 0.5) / 255.0);
}

void main() {
    ivec2 pixel = ivec2(gl_FragCoord.xy) + u_origin;
    ivec2 mask_at = pixel - u_mask_origin;
    if (mask_at.x < 0 || mask_at.y < 0 || mask_at.x >= u_mask_size.x || mask_at.y >= u_mask_size.y ||
        texelFetch(u_mask, mask_at, 0).r <= 0.0)
        discard;

    vec4 cur = u_has_before != 0 ? texelFetch(u_before, mask_at, 0) : vec4(0.0);
    bool touched = false;

    float radius = float(u_size) * 0.5;
    float reach_radius = radius + u_feather;
    float max_reach = (u_shape == 1 ? reach_radius * 1.42 : reach_radius * 1.16) + 1.5;

    float box_left = float(u_box.x);
    float top = float(u_box.y);
    float box_right = float(u_box.x + u_box.z);
    float height = float(u_box.w);
    float start_x = box_left - height;

    vec2 pc = vec2(float(pixel.x) + 0.5, float(pixel.y) + 0.5);
    float target_x_line = pc.x - pc.y + top;
    float line_delta = max_reach * kSqrt2;
    int i_min = max(0, int(floor((target_x_line - line_delta - start_x) / u_line_step)));
    int i_max = int(ceil((target_x_line + line_delta - start_x) / u_line_step));
    bool odd = (u_size & 1) != 0;
    vec4 base_paint = u_paint / 255.0;

    for (int i = i_min; i <= i_max; ++i) {
        float x_line = start_x + float(i) * u_line_step;
        if (x_line >= box_right) break;
        float from_x = max(x_line, box_left);
        float to_x = min(x_line + height, box_right);
        if (to_x - from_x < 0.5) continue;

        vec2 p0 = vec2(from_x, top + (from_x - x_line));
        float seg_len = (to_x - from_x) * kSqrt2;
        bool is_dab = u_follows != 0 && seg_len < 3.0;
        float cos_a = (u_follows != 0 && !is_dab) ? -kInvSqrt2 : 1.0;
        float sin_a = (u_follows != 0 && !is_dab) ? kInvSqrt2 : 0.0;
        float nib = (u_follows != 0 && !is_dab) ? u_nib : (u_follows != 0 ? 1.0 : u_nib);
        uint seed = u_follows != 0 ? hash3(uint(floor(p0.x * 7.0 + 0.5)), uint(floor(p0.y * 13.0 + 0.5)), 0x9Eu) : 0u;

        int max_m = is_dab ? 0 : int(floor(seg_len / u_stamp_step));
        float proj = ((pc.x - p0.x) + (pc.y - p0.y)) * kInvSqrt2;
        int m_min = max(0, int(floor((proj - max_reach) / u_stamp_step)));
        int m_max = min(max_m, int(ceil((proj + max_reach) / u_stamp_step)));

        int laid = 0;
        for (int m = m_min; m <= m_max; ++m) {
            float d = float(m) * u_stamp_step;
            vec2 c = p0 + vec2(kInvSqrt2, kInvSqrt2) * d;
            float cx = odd ? (floor(c.x) + 0.5) : floor(c.x + 0.5);
            float cy = odd ? (floor(c.y) + 0.5) : floor(c.y + 0.5);
            vec2 sampled = ink_at(pc.x - cx, pc.y - cy, pixel, d, seed, cos_a, sin_a, nib, radius);
            float ink = sampled.x;
            if (ink <= 0.0) continue;

            int wanted = int(byte_round(ink));
            if (wanted <= laid) continue;
            float prev = float(laid) / 255.0;
            float step_ink = (float(wanted) / 255.0 - prev) / (1.0 - prev);
            laid = wanted;
            touched = true;

            vec4 color = base_paint;
            if (sampled.y != 0.0) {
                color.rgb = clamp(floor(clamp(color.rgb + sampled.y, 0.0, 1.0) * 255.0 + 0.5) / 255.0, 0.0, 1.0);
            }
            cur = step_ink >= 1.0 ? color : blend_pixels(cur, color, step_ink);
        }
    }

    if (!touched) discard;
    result = cur;
}
)";

// Applies an exact right-angle rotation, flip, or nearest-neighbor scale.
inline constexpr const char* kTransform = R"(uniform sampler2D u_source;
uniform ivec2 u_source_size;
uniform ivec2 u_target;
uniform int u_mode;
out vec4 result;
void main() {
    ivec2 p = ivec2(gl_FragCoord.xy);
    ivec2 s = p;
    if (u_mode == 0) {
        s = ivec2(p.y, u_source_size.y - 1 - p.x);
    } else if (u_mode == 1) {
        s = ivec2(u_source_size.x - 1 - p.y, p.x);
    } else if (u_mode == 2) {
        s = ivec2(u_source_size.x - 1 - p.x, u_source_size.y - 1 - p.y);
    } else if (u_mode == 3) {
        s = ivec2(u_source_size.x - 1 - p.x, p.y);
    } else if (u_mode == 4) {
        s = ivec2(p.x, u_source_size.y - 1 - p.y);
    } else {
        s = min(u_source_size - 1, (p * u_source_size) / u_target);
    }
    result = texelFetch(u_source, s, 0);
}
)";

}  // namespace lsp::gl_shaders
