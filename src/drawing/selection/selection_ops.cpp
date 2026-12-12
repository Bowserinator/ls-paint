#include "drawing/selection/selection_ops.hpp"

#include <algorithm>
#include <cmath>

#include "core/blend_modes.hpp"
#include "util/math.hpp"
#include "util/simd.hpp"

namespace lsp {

namespace {

// A total turn below this is rounding noise, not a turn.
constexpr float kNoTurnDegrees = 1e-3f;
// Taken off a turned block's size before it is rounded up, so a size that is
// a whole number apart from rounding noise stays that number.
constexpr float kSizeSlack = 1e-3f;

PixelBuffer apply_transform(const PixelBuffer& source, ContentTransform transform) {
    switch (transform) {
        case ContentTransform::RotateCw90: return source.rotated_90_cw();
        case ContentTransform::RotateCcw90: return source.rotated_90_ccw();
        case ContentTransform::Rotate180: return source.rotated_180();
        case ContentTransform::FlipHorizontal: return source.flipped_horizontal();
        case ContentTransform::FlipVertical: return source.flipped_vertical();
    }
    return source;
}

// 0/1 mask bytes packed one per pixel so the mask can travel through the same
// PixelBuffer transform as the pixels it masks.
PixelBuffer bytes_to_pixels(const RegionMask& bytes, int width, int height) {
    if (bytes.full()) return PixelBuffer(width, height, kWhite);
    PixelBuffer pixels(width, height, {0, 0, 0, kChannelMax});
    for (int y = 0; y < height; ++y)
        for (int x = 0; x < width; ++x) {
            const std::uint8_t value = bytes[grid_index(x, y, width)] ? kChannelMax : 0;
            pixels.at(x, y) = {value, value, value, kChannelMax};
        }
    return pixels;
}

std::vector<std::uint8_t> pixels_to_bytes(const PixelBuffer& pixels) {
    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(pixels.width()) * pixels.height(), 0);
    for (int y = 0; y < pixels.height(); ++y)
        for (int x = 0; x < pixels.width(); ++x)
            bytes[grid_index(x, y, pixels.width())] = pixels.at(x, y).r != 0 ? 1 : 0;
    return bytes;
}

LSP_MULTIVERSION
void invert_row(Rgba8* row, int count) {
    for (int i = 0; i < count; ++i) row[i] = inverted(row[i]);
}

// The background color is what shows through wherever a selection used to be,
// so vacated pixels are painted with it rather than left transparent. `pixels`
// holds the canvas from `origin` on.
void fill_selected(PixelBuffer& pixels, Point2i origin, const SelectionMask& mask, RectI region, Rgba8 fill) {
    region = region.intersected({origin.x, origin.y, pixels.width(), pixels.height()});
    for (int y = region.y; y < region.bottom(); ++y) {
        Rgba8* row = pixels.row(y - origin.y).data();
        mask.row(y).for_each_run(region.x, region.right(), [&](int begin, int end) {
            std::fill(row + (begin - origin.x), row + (end - origin.x), fill);
        });
    }
}

// Same fill, driven by region-local 0/1 bytes instead of a document mask — the
// shape a floating selection was lifted with travels with the float.
void fill_from_bytes(PixelBuffer& pixels, RectI rect, const RegionMask& bytes, RectI region, Rgba8 fill,
                     Point2i origin = {}) {
    if (rect.empty() || bytes.empty()) return;
    region = region.intersected({origin.x, origin.y, pixels.width(), pixels.height()}).intersected(rect);
    for (int y = region.y; y < region.bottom(); ++y) {
        Rgba8* out = pixels.row(y - origin.y).data() + (region.x - origin.x);
        if (bytes.full()) {
            std::fill_n(out, region.width, fill);
            continue;
        }
        const std::size_t first = grid_index(region.x - rect.x, y - rect.y, rect.width);
        int i = 0;
        while (i < region.width) {
            if (bytes[first + static_cast<std::size_t>(i)] == 0) {
                ++i;
                continue;
            }
            const int start = i;
            while (i < region.width && bytes[first + static_cast<std::size_t>(i)] != 0) ++i;
            std::fill(out + start, out + i, fill);
        }
    }
}

// Whether a block pixel lets what is under it show through.
bool see_through(const std::optional<Rgba8>& transparent, Rgba8 pixel) {
    return transparent && (pixel.a == 0 || (pixel.r == transparent->r && pixel.g == transparent->g &&
                                            pixel.b == transparent->b));
}

// Draws a region-local pixel block into `target` where its mask byte is set.
// Pixels that are not opaque are laid over what is under them.
void stamp_from_bytes(PixelBuffer& target, RectI rect, const PixelBuffer& content,
                      const RegionMask& bytes, RectI region, const std::optional<Rgba8>& transparent,
                      Point2i origin = {}) {
    if (rect.empty() || content.width() <= 0 || bytes.empty()) return;
    region = region.intersected({origin.x, origin.y, target.width(), target.height()}).intersected(rect);
    for (int y = region.y; y < region.bottom(); ++y) {
        const std::span<const Rgba8> from = content.row(y - rect.y);
        const std::size_t marks = grid_index(0, y - rect.y, rect.width);
        const std::span<Rgba8> onto = target.row(y - origin.y);
        for (int x = region.x; x < region.right(); ++x) {
            if (!bytes[marks + static_cast<std::size_t>(x - rect.x)]) continue;
            const Rgba8 pixel = from[static_cast<std::size_t>(x - rect.x)];
            if (see_through(transparent, pixel) || pixel.a == 0) continue;
            Rgba8& under = onto[static_cast<std::size_t>(x - origin.x)];
            under = pixel.a == kChannelMax ? pixel : blend_fn_for(BlendMode::Normal)(under, pixel, 1.0f);
        }
    }
}

RegionMask resample(const RegionMask& source, int source_width, int source_height, int width, int height) {
    if (width <= 0 || height <= 0 || source_width <= 0 || source_height <= 0 || source.empty()) return {};
    if (source.full()) return RegionMask::filled(static_cast<std::size_t>(width) * height);
    std::vector<std::uint8_t> result(static_cast<std::size_t>(width) * height, 0);
    bool any = false;
    for (int y = 0; y < height; ++y) {
        const int source_y = nearest_source_index(y, source_height, height);
        for (int x = 0; x < width; ++x) {
            const bool set =
                source[grid_index(nearest_source_index(x, source_width, width), source_y, source_width)] != 0;
            result[grid_index(x, y, width)] = set ? 1 : 0;
            any = any || set;
        }
    }
    // A selection never shrinks to nothing: it keeps at least one pixel.
    if (!any) result[grid_index(width / 2, height / 2, width)] = 1;
    return result;
}

// The size of the block that holds a `width` by `height` block turned by `turn`.
std::pair<int, int> turned_size(int width, int height, Turn turn) {
    return {ceil_to_int(std::abs(turn.cosine) * width + std::abs(turn.sine) * height - kSizeSlack),
            ceil_to_int(std::abs(turn.sine) * width + std::abs(turn.cosine) * height - kSizeSlack)};
}

// A block turned about its centre: the pixels and the mask that says which of
// them belong to it.
struct TurnedBlock {
    PixelBuffer pixels;
    std::vector<std::uint8_t> mask;
};

// Turns a block by `radians`. The box grows so its corners fit, and a pixel is
// sampled from the single pixel its centre lands on, the way a rescale samples,
// so a turn never softens an edge. A destination that came from outside the
// block, or from a pixel the mask leaves out, stays unset.
TurnedBlock turned_block(const PixelBuffer& source, const RegionMask& source_mask, float radians) {
    // A quarter turn has to come out exactly as the right-angle transform does,
    // which turn_by() takes care of.
    const Turn turn = turn_by(radians);
    const float straight = turn.cosine;
    const float square = turn.sine;
    const auto [width, height] = turned_size(source.width(), source.height(), turn);

    TurnedBlock result{PixelBuffer(width, height),
                       std::vector<std::uint8_t>(static_cast<std::size_t>(width) * height, 0)};
    if (source.width() <= 0 || source.height() <= 0) return result;

    const float source_centre_x = source.width() / 2.0f;
    const float source_centre_y = source.height() / 2.0f;
    const float centre_x = width / 2.0f;
    const float centre_y = height / 2.0f;

    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            // Back from a turned pixel to the pixel its centre came from.
            const float dx = pixel_center(x) - centre_x;
            const float dy = pixel_center(y) - centre_y;
            const int source_x = floor_to_int(dx * straight + dy * square + source_centre_x);
            const int source_y = floor_to_int(-dx * square + dy * straight + source_centre_y);
            if (!source.contains(source_x, source_y)) continue;
            const std::size_t index = grid_index(source_x, source_y, source.width());
            if (index >= source_mask.size() || source_mask[index] == 0) continue;
            result.pixels.at(x, y) = source.at(source_x, source_y);
            result.mask[grid_index(x, y, width)] = 1;
        }
    }
    return result;
}

bool has_selection(const SelectionMask& mask) { return mask.active() && !mask.bounds().empty(); }

// Starts an edit of the floating contents, lifting them first when needed.
// False when there is nothing selected to edit.
bool begin_float_edit(const PixelBuffer& pixels, SelectionMask& mask,
                      std::optional<FloatingContents>& floating, Rgba8 fill, SelectionEdit& edit,
                      Point2i origin) {
    if (!has_selection(mask)) return false;
    edit.mask_before = mask;
    edit.float_before = floating;
    lift_contents(pixels, mask, floating, fill, origin);
    return floating.has_value();
}

SelectionEdit finish_float_edit(SelectionEdit edit, const SelectionMask& mask,
                                const std::optional<FloatingContents>& floating) {
    edit.mask_after = mask;
    edit.float_after = floating;
    return edit;
}

// Rebuilds the document mask from a floating selection's local mask, which is
// what keeps the two in step after a move, rotate or resize.
void sync_mask(SelectionMask& mask, const FloatingContents& contents) {
    mask.assign_region(contents.position, contents.mask);
}

// Brings `source` up to the turned state, for an operation that samples it
// directly. Turns after this one start a fresh run from the new box.
void bake_turn(FloatingContents& contents) {
    if (contents.rotation == 0.0f) return;
    contents.source = contents.content;
    contents.source_mask = contents.mask;
    contents.rotation = 0.0f;
}

}  // namespace

void invert_colors(PixelBuffer& pixels, const SelectionMask& mask, RectI region, Point2i origin) {
    const RectI held{origin.x, origin.y, pixels.width(), pixels.height()};
    region = region.intersected(held);
    if (region.empty()) return;
    const bool masked = mask.active() && !mask.empty();
    for (int y = region.y; y < region.bottom(); ++y) {
        Rgba8* row = pixels.row(y - origin.y).data() + (region.x - origin.x);
        if (!masked) {
            invert_row(row, region.width);
            continue;
        }
        const MaskRow cells = mask.row(y);
        if (cells.unrestricted()) continue;
        cells.for_each_run(region.x, region.right(),
                           [&](int begin, int end) { invert_row(row + (begin - region.x), end - begin); });
    }
}

PixelBuffer with_color_cleared(const PixelBuffer& pixels, Rgba8 color) {
    PixelBuffer result = pixels;
    for (int y = 0; y < result.height(); ++y)
        for (Rgba8& pixel : result.row(y))
            if (pixel.r == color.r && pixel.g == color.g && pixel.b == color.b) pixel = kTransparent;
    return result;
}

ClipboardContent capture_clipboard(const PixelBuffer& pixels, const SelectionMask& mask) {
    if (!has_selection(mask)) return {};
    const RectI region = mask.bounds().intersected(pixels.bounds());
    if (region.empty()) return {};

    ClipboardContent clip;
    clip.width = region.width;
    clip.height = region.height;
    clip.mask = mask.extract_region(region);
    clip.pixels = pixels.copy_region(region);
    return clip;
}

ClipboardContent clipboard_from_block(PixelBuffer block, const SelectionMask& mask) {
    if (!has_selection(mask)) return {};
    const RectI region = mask.bounds();
    if (block.width() != region.width || block.height() != region.height) return {};

    ClipboardContent clip;
    clip.width = region.width;
    clip.height = region.height;
    clip.mask = mask.extract_region(region);
    clip.pixels = std::move(block);
    return clip;
}

ClipboardContent capture_floating(const FloatingContents& contents, RectI canvas) {
    if (contents.empty()) return {};
    const RectI visible = contents.position.intersected(canvas);
    if (visible.empty()) return {};

    const RectI local{visible.x - contents.position.x, visible.y - contents.position.y, visible.width,
                      visible.height};
    ClipboardContent clip;
    clip.width = visible.width;
    clip.height = visible.height;
    clip.pixels = contents.content.copy_region(local);
    clip.mask.resize(static_cast<std::size_t>(clip.width) * clip.height);
    for (int y = 0; y < clip.height; ++y)
        for (int x = 0; x < clip.width; ++x)
            clip.mask[grid_index(x, y, clip.width)] =
                contents.mask[grid_index(local.x + x, local.y + y, contents.position.width)];
    return clip;
}

RectI erase_area(const SelectionMask& mask, const std::optional<FloatingContents>& floating, RectI canvas) {
    return (floating ? floating->origin : mask.bounds()).intersected(canvas);
}

SelectionEdit erase_contents(PixelBuffer& block, Point2i origin, SelectionMask& mask,
                             std::optional<FloatingContents>& floating, Rgba8 fill) {
    const RectI held{origin.x, origin.y, block.width(), block.height()};
    SelectionEdit edit;
    edit.mask_before = mask;
    edit.mask_after = mask;

    if (floating) {
        // The contents are not in the layer: discarding them only has to fill
        // the origin they were lifted from, so everything the float hovered
        // over in the meantime survives untouched.
        edit.float_before = floating;
        edit.float_after = std::nullopt;
        edit.region = floating->origin.intersected(held);
        if (!edit.region.empty()) {
            const PixelBuffer before = block;
            fill_from_bytes(block, floating->origin, floating->origin_mask, edit.region, fill, origin);
            edit.pixels = PixelDelta::between_region(before, block, origin);
        }
        floating.reset();
        return edit;
    }

    const RectI region = mask.bounds().intersected(held);
    if (region.empty()) return {};
    edit.region = region;
    const PixelBuffer before = block;
    fill_selected(block, origin, mask, region, fill);
    edit.pixels = PixelDelta::between_region(before, block, origin);
    return edit;
}

SelectionEdit erase_contents(PixelBuffer& pixels, SelectionMask& mask,
                             std::optional<FloatingContents>& floating, Rgba8 fill) {
    return erase_contents(pixels, Point2i{}, mask, floating, fill);
}

FloatingContents float_block(PixelBuffer content, std::vector<std::uint8_t> mask, int x, int y) {
    FloatingContents contents;
    if (content.width() <= 0 || content.height() <= 0) return contents;

    const std::size_t count = static_cast<std::size_t>(content.width()) * content.height();
    const RegionMask cells = mask.size() == count ? RegionMask(std::move(mask)) : RegionMask::filled(count);

    contents.position = RectI{x, y, content.width(), content.height()};
    contents.source = content;
    contents.source_mask = cells;
    contents.content = std::move(content);
    contents.mask = cells;
    return contents;
}

bool needs_lift(const SelectionMask& mask, const std::optional<FloatingContents>& floating) {
    return !floating && has_selection(mask);
}

RectI contents_footprint(const std::optional<FloatingContents>& floating) {
    return floating ? floating->position.united(floating->origin) : RectI{};
}

void stretch_contents(SelectionMask& mask, FloatingContents& contents, RectI new_bounds) {
    if (contents.empty() || new_bounds.empty()) return;
    bake_turn(contents);
    if (contents.source.width() > 0 && !contents.source_mask.empty()) {
        contents.content = contents.source;
        contents.mask = contents.source_mask;
    }
    contents.position = new_bounds;
    mask.fill_rect(new_bounds);
}

void lift_contents(const PixelBuffer& pixels, const SelectionMask& mask,
                   std::optional<FloatingContents>& floating, Rgba8 fill, Point2i origin) {
    if (floating) return;
    const RectI bounds = mask.bounds().intersected({origin.x, origin.y, pixels.width(), pixels.height()});
    if (!mask.active() || bounds.empty()) return;

    FloatingContents contents;
    contents.position = bounds;
    contents.mask = mask.region_mask(bounds);
    contents.source_mask = contents.mask;
    contents.content = pixels.copy_region({bounds.x - origin.x, bounds.y - origin.y, bounds.width, bounds.height});
    contents.source = contents.content;
    contents.origin = bounds;
    contents.origin_mask = contents.mask;
    contents.fill = fill;
    floating = std::move(contents);
}

void translate_contents(SelectionMask& mask, FloatingContents& contents, int dx, int dy) {
    if (contents.empty() || (dx == 0 && dy == 0)) return;
    contents.position.x += dx;
    contents.position.y += dy;
    // The box a run of turns revolves about travels with the contents.
    contents.turn_bounds.x += dx;
    contents.turn_bounds.y += dy;
    sync_mask(mask, contents);
}

SelectionEdit transform_contents(const PixelBuffer& pixels, SelectionMask& mask,
                                 std::optional<FloatingContents>& floating, ContentTransform transform,
                                 Rgba8 fill, Point2i origin) {
    SelectionEdit edit;
    if (!begin_float_edit(pixels, mask, floating, fill, edit, origin)) return {};

    FloatingContents& contents = *floating;
    const RectI old_position = contents.position;
    bake_turn(contents);

    // The transform runs on the full-resolution source, and the visible copy
    // is resampled from the result. Rotating a squashed selection therefore
    // keeps its size while staying as sharp as the originals, so a later
    // scale-up is never based on a copy an earlier rescale had thinned.
    const int source_width = contents.source.width();
    const int source_height = contents.source.height();
    const PixelBuffer transformed_source = apply_transform(contents.source, transform);
    const RegionMask transformed_source_mask =
        contents.source_mask.full()
            ? RegionMask::filled(static_cast<std::size_t>(transformed_source.width()) * transformed_source.height())
            : RegionMask(pixels_to_bytes(
                  apply_transform(bytes_to_pixels(contents.source_mask, source_width, source_height), transform)));
    const PixelBuffer transformed_content = apply_transform(contents.content, transform);

    contents.source = transformed_source;
    contents.source_mask = transformed_source_mask;
    contents.position = {old_position.x + (old_position.width - transformed_content.width()) / 2,
                         old_position.y + (old_position.height - transformed_content.height()) / 2,
                         transformed_content.width(), transformed_content.height()};
    contents.content = contents.source.scaled(contents.position.width, contents.position.height);
    contents.mask = resample(contents.source_mask, contents.source.width(), contents.source.height(),
                             contents.position.width, contents.position.height);
    sync_mask(mask, contents);
    return finish_float_edit(std::move(edit), mask, floating);
}

SelectionEdit rotate_contents(const PixelBuffer& pixels, SelectionMask& mask,
                              std::optional<FloatingContents>& floating, float degrees, Rgba8 fill,
                              Point2i origin) {
    SelectionEdit edit;
    if (!begin_float_edit(pixels, mask, floating, fill, edit, origin)) return {};

    FloatingContents& contents = *floating;
    if (contents.rotation == 0.0f) contents.turn_bounds = contents.position;
    contents.rotation = wrap_degrees(contents.rotation + degrees);
    if (std::abs(contents.rotation) < kNoTurnDegrees) contents.rotation = 0.0f;

    // Every turn lays the source out at the run's box and turns it by the total
    // angle, so a second turn resamples the lifted originals rather than the
    // copy the first one made: a run of turns cannot pile up losses, and the
    // box grows around the centre the run started with.
    const int base_width = contents.turn_bounds.width;
    const int base_height = contents.turn_bounds.height;
    const bool laid_out =
        contents.source.width() == base_width && contents.source.height() == base_height;
    const PixelBuffer base_pixels =
        laid_out ? contents.source : contents.source.scaled(base_width, base_height);
    const RegionMask base_mask =
        laid_out ? contents.source_mask
                 : resample(contents.source_mask, contents.source.width(), contents.source.height(),
                            base_width, base_height);

    TurnedBlock turned = turned_block(base_pixels, base_mask, radians_from_degrees(contents.rotation));
    const float centre_x = contents.turn_bounds.x + base_width / 2.0f;
    const float centre_y = contents.turn_bounds.y + base_height / 2.0f;
    contents.position = {round_to_int(centre_x - turned.pixels.width() / 2.0f),
                         round_to_int(centre_y - turned.pixels.height() / 2.0f), turned.pixels.width(),
                         turned.pixels.height()};
    contents.content = std::move(turned.pixels);
    contents.mask = std::move(turned.mask);
    // A run that has turned all the way round is over: the next turn starts a
    // fresh one.
    if (contents.rotation == 0.0f) contents.turn_bounds = {};
    sync_mask(mask, contents);
    return finish_float_edit(std::move(edit), mask, floating);
}

void turn_for_display(SelectionMask& mask, FloatingContents& contents, float degrees) {
    if (contents.empty()) return;
    if (contents.rotation == 0.0f) contents.turn_bounds = contents.position;
    contents.rotation = wrap_degrees(contents.rotation + degrees);
    if (std::abs(contents.rotation) < kNoTurnDegrees) contents.rotation = 0.0f;

    const int base_width = contents.turn_bounds.width;
    const int base_height = contents.turn_bounds.height;
    const bool laid_out = contents.source.width() == base_width && contents.source.height() == base_height;
    contents.content = laid_out ? contents.source : contents.source.scaled(base_width, base_height);
    contents.mask = laid_out ? contents.source_mask
                             : resample(contents.source_mask, contents.source.width(), contents.source.height(),
                                        base_width, base_height);

    const auto [width, height] =
        turned_size(base_width, base_height, turn_by(radians_from_degrees(contents.rotation)));
    const float centre_x = contents.turn_bounds.x + base_width / 2.0f;
    const float centre_y = contents.turn_bounds.y + base_height / 2.0f;
    contents.position = {round_to_int(centre_x - width / 2.0f), round_to_int(centre_y - height / 2.0f), width,
                         height};
    contents.display_turned = true;
    if (contents.rotation == 0.0f) contents.turn_bounds = {};
    mask.fill_rect(contents.position);
}

SelectionEdit scale_contents(const PixelBuffer& pixels, SelectionMask& mask,
                             std::optional<FloatingContents>& floating, int width, int height,
                             Rgba8 fill, Point2i origin) {
    if (width <= 0 || height <= 0 || !has_selection(mask)) return {};

    const std::optional<FloatingContents> float_before = floating;  // before the lift: undo drops it
    lift_contents(pixels, mask, floating, fill, origin);
    if (!floating) return {};

    const RectI position = floating->position;
    SelectionEdit edit = resize_selection(mask, floating, {position.x, position.y, width, height});
    edit.float_before = float_before;
    return edit;
}

SelectionEdit skew_contents(const PixelBuffer& pixels, SelectionMask& mask,
                            std::optional<FloatingContents>& floating, float horizontal_degrees,
                            float vertical_degrees, Rgba8 fill, Point2i origin) {
    SelectionEdit edit;
    if (!begin_float_edit(pixels, mask, floating, fill, edit, origin)) return {};

    FloatingContents& contents = *floating;
    const int width = contents.content.width();
    const int height = contents.content.height();
    const PixelBuffer shape = bytes_to_pixels(contents.mask, width, height);
    const Rgba8 outside{0, 0, 0, kChannelMax};

    PixelBuffer skewed = contents.content.skewed_horizontal(horizontal_degrees, kTransparent)
                             .skewed_vertical(vertical_degrees, kTransparent);
    const PixelBuffer skewed_shape =
        shape.skewed_horizontal(horizontal_degrees, outside).skewed_vertical(vertical_degrees, outside);
    if (skewed.width() <= 0 || skewed_shape.width() <= 0) {
        // Too large a shear: leave the selection as it was.
        floating = edit.float_before;
        mask = edit.mask_before;
        return {};
    }
    contents.content = std::move(skewed);
    contents.mask = pixels_to_bytes(skewed_shape);
    contents.position = {contents.position.x, contents.position.y, contents.content.width(),
                         contents.content.height()};
    // The skewed picture is the new full-resolution state, and any run of
    // turns that was under way is over.
    contents.source = contents.content;
    contents.source_mask = contents.mask;
    contents.rotation = 0.0f;
    contents.turn_bounds = {};
    sync_mask(mask, contents);
    return finish_float_edit(std::move(edit), mask, floating);
}

SelectionEdit resize_selection(SelectionMask& mask, std::optional<FloatingContents>& floating,
                               RectI new_bounds) {
    if (new_bounds.empty() || !has_selection(mask)) return {};

    SelectionEdit edit;
    edit.mask_before = mask;
    edit.float_before = floating;

    if (floating) {
        FloatingContents& contents = *floating;
        bake_turn(contents);
        // Every rescale samples the lifted originals, never the output of an
        // earlier one: squashing and then stretching back restores the pixels
        // it started with instead of magnifying the thinned copy.
        const PixelBuffer& sample = contents.source.width() > 0 ? contents.source : contents.content;
        const RegionMask& sample_mask = contents.source_mask.empty() ? contents.mask : contents.source_mask;
        contents.content = sample.scaled(new_bounds.width, new_bounds.height);
        contents.mask = resample(sample_mask, sample.width(), sample.height(), new_bounds.width,
                                 new_bounds.height);
        contents.position = new_bounds;
        sync_mask(mask, contents);
    } else {
        const RectI old_bounds = mask.bounds();
        const RegionMask cells = resample(mask.region_mask(old_bounds), old_bounds.width, old_bounds.height,
                                          new_bounds.width, new_bounds.height);
        mask.assign_region(new_bounds, cells);
    }

    return finish_float_edit(std::move(edit), mask, floating);
}

SelectionEdit commit_contents(PixelBuffer& block, Point2i origin, SelectionMask& mask,
                              std::optional<FloatingContents>& floating,
                              std::optional<Rgba8> transparent) {
    if (!floating || floating->empty()) return {};

    SelectionEdit edit;
    edit.mask_before = mask;
    edit.mask_after = mask;
    edit.float_before = floating;
    edit.float_after = std::nullopt;
    edit.region = contents_footprint(floating).intersected({origin.x, origin.y, block.width(), block.height()});

    if (!edit.region.empty()) {
        const PixelBuffer before = block;
        fill_from_bytes(block, floating->origin, floating->origin_mask, edit.region, floating->fill, origin);
        stamp_from_bytes(block, floating->position, floating->content, floating->mask, edit.region, transparent,
                         origin);
        edit.pixels = PixelDelta::between_region(before, block, origin);
    }
    floating.reset();
    return edit;
}

SelectionEdit commit_contents(PixelBuffer& pixels, SelectionMask& mask,
                              std::optional<FloatingContents>& floating,
                              std::optional<Rgba8> transparent) {
    return commit_contents(pixels, Point2i{}, mask, floating, transparent);
}

void draw_floating(PixelBuffer& target, const FloatingContents& contents, RectI region,
                   std::optional<Rgba8> transparent, Point2i origin) {
    if (contents.empty()) return;
    region = region.intersected({origin.x, origin.y, target.width(), target.height()});
    if (region.empty()) return;
    fill_from_bytes(target, contents.origin, contents.origin_mask, region, contents.fill, origin);
    stamp_from_bytes(target, contents.position, contents.content, contents.mask, region, transparent, origin);
}

}  // namespace lsp
