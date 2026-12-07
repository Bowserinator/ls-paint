#include "app/app_controller.hpp"

#include <algorithm>
#include <cmath>

#include "config.hpp"
#include "history/commands/canvas_resize_command.hpp"
#include "history/commands/paint_stroke_command.hpp"
#include "history/commands/selection_edit_command.hpp"
#include "io/clipboard.hpp"
#include "selection/selection_ops.hpp"
#include "tools/stroke_recorder.hpp"
#include "utils/path_text.hpp"

namespace lsp {

AppController::AppController(CanvasBackendKind backend)
    : m_document(kDefaultCanvasWidth, kDefaultCanvasHeight, backend),
      m_history(m_document),
      m_context{m_document, m_history, m_brush, m_colors, m_selection_shape, m_shape_options,
                m_text_options, m_tool_ui},
      m_router(m_registry, m_context, m_document_mutex) {}

void AppController::commit_text(Point2f origin, std::string_view text, Rgba8 color, std::optional<RectI> box,
                                std::span<const TextStyle> styles) {
    const std::lock_guard lock(m_document_mutex);
    if (text.empty()) return;
    PixelBuffer pixels = m_document.snapshot();
    raster::Target target{pixels, &m_document.selection()};
    SelectionMask cut;
    if (box) {
        // A box wholly off the paper holds nothing, and an empty mask would
        // hold nothing back.
        if (box->intersected(m_document.bounds()).empty()) return;
        cut = SelectionMask(m_document.width(), m_document.height());
        cut.fill_rect(*box);
        cut.intersect(m_document.selection());
        target.clip = &cut;
    }
    StrokeRecorder recorder(m_document);
    const RectI touched = draw_text(target, origin, text, m_text_options, color, styles);
    if (touched.empty()) return;
    m_document.write_pixels(pixels, touched);
    recorder.commit(m_history);
}

void AppController::resize_canvas(int width, int height, Rgba8 fill) {
    const std::lock_guard lock(m_document_mutex);
    if (width <= 0 || height <= 0 || width > kMaxCanvasDimension || height > kMaxCanvasDimension) return;
    if (width == m_document.width() && height == m_document.height()) return;
    edit_geometry([&] { m_document.resize(width, height, m_document.vacated(fill)); }, true);
}

void AppController::crop_to_selection() {
    const std::lock_guard lock(m_document_mutex);
    const RectI region = m_document.selection().bounds();
    if (region.empty()) return;
    edit_geometry([&] { m_document.crop_to(region); });
}

void AppController::rotate(CanvasDocument::Rotation rotation) {
    const std::lock_guard lock(m_document_mutex);
    edit_geometry([&] { m_document.rotate(rotation); });
}

void AppController::flip_horizontal() {
    const std::lock_guard lock(m_document_mutex);
    edit_geometry([&] { m_document.flip_horizontal(); });
}

void AppController::flip_vertical() {
    const std::lock_guard lock(m_document_mutex);
    edit_geometry([&] { m_document.flip_vertical(); });
}

void AppController::resize_and_skew(int width, int height, float horizontal_degrees,
                                    float vertical_degrees, Rgba8 fill) {
    const std::lock_guard lock(m_document_mutex);
    if (width <= 0 || height <= 0 || width > kMaxCanvasDimension || height > kMaxCanvasDimension) return;
    // A degree that is not a number is no shear at all.
    if (!std::isfinite(horizontal_degrees)) horizontal_degrees = 0.0f;
    if (!std::isfinite(vertical_degrees)) vertical_degrees = 0.0f;
    const bool skewed = horizontal_degrees != 0.0f || vertical_degrees != 0.0f;

    if (m_document.selection().active()) {
        const RectI bounds = m_document.selection().bounds();
        const Rgba8 vacated = vacated_fill();
        SelectionEdit edit;
        // Both steps work on the floating contents, so together they undo as one.
        auto absorb = [&edit](SelectionEdit step) {
            if (step.empty()) return;
            if (edit.empty()) {
                edit = std::move(step);
                return;
            }
            edit.mask_after = std::move(step.mask_after);
            edit.float_after = std::move(step.float_after);
        };
        if (width != bounds.width || height != bounds.height) {
            const LiftSource source = lift_source();
            absorb(scale_contents(source.pixels, m_document.selection(), m_document.floating(), width, height,
                                  vacated, source.origin));
        }
        if (skewed) {
            const LiftSource source = lift_source();
            absorb(skew_contents(source.pixels, m_document.selection(), m_document.floating(),
                                 horizontal_degrees, vertical_degrees, vacated, source.origin));
        }
        push_selection_edit(std::move(edit));
        return;
    }

    const bool resized = width != m_document.width() || height != m_document.height();
    if (!resized && !skewed) return;
    edit_geometry([&] {
        if (resized) m_document.scale(width, height);
        if (skewed) m_document.skew(horizontal_degrees, vertical_degrees, m_document.vacated(fill));
    }, true);
}

// Whole-image geometry always ends deselected: the mask belongs to the old
// geometry, so only undo has anything to put back.
void AppController::push_geometry_edit(PixelBuffer before, SelectionMask selection_before) {
    const std::lock_guard lock(m_document_mutex);
    m_history.push(std::make_unique<CanvasResizeCommand>(std::move(before), std::move(selection_before),
                                                         std::nullopt));
}

void AppController::commit_selection_contents() {
    const std::lock_guard lock(m_document_mutex);
    m_context.commit_selection();
}

bool AppController::discard_floating() {
    const std::lock_guard lock(m_document_mutex);
    if (!m_document.floating()) return false;
    m_document.floating().reset();
    m_document.selection().clear();
    m_document.mark_dirty(m_document.bounds());
    return true;
}

// Makes a floating block the live selection: the contents hover over the
// canvas while the mask — and so the marching ants — describes where they sit.
void AppController::install_floating(FloatingContents contents) {
    const std::lock_guard lock(m_document_mutex);
    const RectI position = contents.position;
    const std::vector<std::uint8_t> mask = contents.mask;
    m_document.floating() = std::move(contents);
    m_document.selection().clear();
    m_document.selection().replace_region(position, mask);
    m_document.mark_dirty(position);
}

void AppController::undo() {
    const std::lock_guard lock(m_document_mutex);
    m_history.undo();
}

void AppController::redo() {
    const std::lock_guard lock(m_document_mutex);
    m_history.redo();
}

void AppController::select_all() {
    const std::lock_guard lock(m_document_mutex);
    commit_selection_contents();
    m_document.selection().fill_rect(m_document.bounds());
}

void AppController::invert_selection() {
    const std::lock_guard lock(m_document_mutex);
    commit_selection_contents();
    m_document.selection().invert();
}

void AppController::clear_selection() {
    const std::lock_guard lock(m_document_mutex);
    commit_selection_contents();
    m_document.selection().clear();
}

void AppController::set_transparent_selection(bool on) {
    const std::lock_guard lock(m_document_mutex);
    m_transparent_selection = on;
    refresh_transparent_color();
}

Rgba8 AppController::vacated_fill() const {
    return m_document.vacated(m_colors.ink(PointerButton::Secondary));
}

void AppController::refresh_transparent_color() {
    const std::lock_guard lock(m_document_mutex);
    m_document.set_transparent_color(
        m_transparent_selection ? std::optional<Rgba8>(m_colors.ink(PointerButton::Secondary))
                                : std::nullopt);
}

void AppController::push_selection_edit(SelectionEdit edit) {
    const std::lock_guard lock(m_document_mutex);
    if (edit.empty()) return;
    // A float-only edit never touches a pixel region, but taking the float
    // away (or moving it) repaints everything it covered.
    if (edit.float_before || edit.float_after)
        m_document.mark_dirty(m_document.bounds());
    else
        m_document.mark_dirty(edit.region);
    m_history.push(make_selection_edit(std::move(edit)));
}

void AppController::copy_selection() {
    const std::lock_guard lock(m_document_mutex);
    (void)copy_selected_block();
}

void AppController::cut_selection() {
    const std::lock_guard lock(m_document_mutex);
    erase_selected(copy_selected_block());
}

void AppController::delete_selection_contents() {
    const std::lock_guard lock(m_document_mutex);
    erase_selected({});
}

PixelBuffer AppController::copy_selected_block() {
    const std::lock_guard lock(m_document_mutex);
    const SelectionMask& selection = m_document.selection();
    if (m_document.floating() || !selection.active() || selection.bounds().empty()) {
        // With nothing selected the whole canvas goes to the system clipboard,
        // so a selection copied earlier must not be pasted in its place.
        m_clipboard = m_document.floating() ? capture_floating(*m_document.floating(), m_document.bounds())
                                            : ClipboardContent{};
        // The same pixels also go to the system clipboard, so they can be
        // pasted into another application. The selection clipboard already
        // holds them.
        (void)copy_to_clipboard();
        return {};
    }

    // Only the selection's own pixels are read, once, and shared by both
    // clipboards and the erase that follows a cut.
    PixelBuffer block = m_document.read_block(selection.bounds());
    m_clipboard = clipboard_from_block(block, selection);
    send_to_system_clipboard(block);
    return block;
}

void AppController::send_to_system_clipboard(PixelBuffer image) {
    // Other programs only see the picture, so the background color is made
    // transparent in it.
    m_system_copy = m_transparent_selection ? with_color_cleared(image, m_colors.ink(PointerButton::Secondary))
                                            : std::move(image);
    Clipboard::set_image_async(m_system_copy);
}

void AppController::erase_selected(PixelBuffer block) {
    const RectI area = erase_area(m_document.selection(), m_document.floating(), m_document.bounds());
    if (block.width() != area.width || block.height() != area.height)
        block = area.empty() ? PixelBuffer{} : m_document.read_block(area);
    SelectionEdit edit = erase_contents(block, {area.x, area.y}, m_document.selection(), m_document.floating(),
                                        vacated_fill());
    if (!edit.region.empty()) m_document.write_block({area.x, area.y}, block);
    push_selection_edit(std::move(edit));
}

void AppController::invert_colors() {
    const std::lock_guard lock(m_document_mutex);
    commit_selection_contents();
    const RectI region = copy_source_rect();
    if (region.empty()) return;

    const PixelBuffer before = m_document.snapshot();
    PixelBuffer pixels = before;
    lsp::invert_colors(pixels, m_document.selection(), region);
    m_document.write_pixels(pixels, region);
    PixelDelta delta = PixelDelta::between(before, pixels, region);
    if (delta.empty()) return;
    m_history.push(std::make_unique<PaintStrokeCommand>(std::move(delta)));
}

void AppController::paste_clipboard() {
    const std::lock_guard lock(m_document_mutex);
    if (m_clipboard.empty()) return;
    commit_selection_contents();

    // A block the canvas cannot hold grows the canvas, as pasting an image does.
    const int width = std::max(m_document.width(), m_clipboard.width);
    const int height = std::max(m_document.height(), m_clipboard.height);
    if (width != m_document.width() || height != m_document.height()) {
        edit_geometry([&] {
            m_document.resize(width, height, m_document.vacated(kWhite));
            install_floating(float_block(m_clipboard.pixels, m_clipboard.mask, 0, 0));
        });
        return;
    }

    // The block hovers over the canvas until the paste is applied, so the
    // pixels it covers are left alone for now.
    SelectionEdit edit;
    edit.mask_before = m_document.selection();
    install_floating(float_block(m_clipboard.pixels, m_clipboard.mask, 0, 0));
    edit.mask_after = m_document.selection();
    edit.float_after = m_document.floating();
    push_selection_edit(std::move(edit));
}

void AppController::transform_selection_contents(ContentTransform transform) {
    const std::lock_guard lock(m_document_mutex);
    const LiftSource source = lift_source();
    push_selection_edit(transform_contents(source.pixels, m_document.selection(), m_document.floating(),
                                           transform, vacated_fill(), source.origin));
}

AppController::LiftSource AppController::lift_source() const {
    if (!needs_lift(m_document.selection(), m_document.floating())) return {};
    const RectI area = m_document.selection().bounds().intersected(m_document.bounds());
    return {m_document.read_block(area), {area.x, area.y}};
}

IoResult AppController::new_document() {
    const std::lock_guard lock(m_document_mutex);
    m_document.restore(PixelBuffer(kDefaultCanvasWidth, kDefaultCanvasHeight, kWhite));
    m_document.set_transparent_background(false);
    m_history.clear();
    m_current_path.clear();
    return IoResult::success();
}

IoResult AppController::open_document(const std::filesystem::path& path) {
    const std::lock_guard lock(m_document_mutex);
    LoadResult loaded = load(path);
    if (!loaded.ok) return IoResult::failure(loaded.error);
    if (loaded.pixels.width() > kMaxCanvasDimension || loaded.pixels.height() > kMaxCanvasDimension)
        return IoResult::failure("Image is larger than the canvas limit: " + utf8_from_path(path));

    const bool transparent = m_keep_transparency && has_transparency(loaded.pixels);
    m_document.restore(m_keep_transparency ? std::move(loaded.pixels)
                                           : flatten_to_opaque(loaded.pixels, m_colors.ink(PointerButton::Secondary)));
    m_document.set_transparent_background(transparent);
    m_history.clear();
    m_current_path = path;
    return IoResult::success();
}

IoResult AppController::save_document(const std::filesystem::path& path, ImageFormat format) {
    const std::lock_guard lock(m_document_mutex);
    (void)m_document.flush();
    std::string error;
    if (!save(m_document, path, format, &error)) return IoResult::failure(error);
    m_current_path = path;
    m_history.mark_clean();
    return IoResult::success();
}

IoResult AppController::save_document() {
    const std::lock_guard lock(m_document_mutex);
    if (!has_current_path()) return IoResult::failure("No file name yet");
    const std::optional<ImageFormat> format = format_from_extension(m_current_path);
    if (!format) return IoResult::failure("Unknown file extension: " + utf8_from_path(m_current_path));
    return save_document(m_current_path, *format);
}

std::string AppController::display_name() const {
    return has_current_path() ? utf8_from_path(m_current_path.filename()) : "untitled";
}

std::filesystem::path AppController::default_directory() const {
    if (has_current_path()) {
        const std::filesystem::path parent = m_current_path.parent_path();
        if (!parent.empty()) return parent;
    }
    std::error_code error;
    std::filesystem::path current = std::filesystem::current_path(error);
    return error ? std::filesystem::path{} : current;
}

RectI AppController::copy_source_rect() const {
    const SelectionMask& selection = m_document.selection();
    if (selection.active()) return selection.bounds().intersected(m_document.bounds());
    return m_document.bounds();
}

IoResult AppController::copy_to_clipboard() {
    const std::lock_guard lock(m_document_mutex);
    (void)m_document.flush();
    const RectI region = copy_source_rect();
    if (region.empty()) return IoResult::failure("There is nothing to copy");
    send_to_system_clipboard(m_document.display_region(region));
    return IoResult::success();
}

bool AppController::is_own_copy(const PixelBuffer& image) const {
    return !m_clipboard.empty() && (image == m_clipboard.pixels || image == m_system_copy);
}

IoResult AppController::paste_from_file(const std::filesystem::path& path) {
    const std::lock_guard lock(m_document_mutex);
    LoadResult loaded = load(path);
    if (!loaded.ok) return IoResult::failure(loaded.error);
    return paste_image(std::move(loaded.pixels));
}

IoResult AppController::paste_image(PixelBuffer image) {
    const std::lock_guard lock(m_document_mutex);
    if (image.width() <= 0 || image.height() <= 0) return IoResult::failure("There is nothing to paste");
    if (image.width() > kMaxCanvasDimension || image.height() > kMaxCanvasDimension)
        return IoResult::failure("The image is larger than the canvas limit");

    if (!m_keep_transparency && has_transparency(image))
        image = flatten_to_opaque(image, m_colors.ink(PointerButton::Secondary));

    const int width = std::max(m_document.width(), image.width());
    const int height = std::max(m_document.height(), image.height());

    // The canvas grows only where the pasted image needs it. The block itself
    // only hovers on it: nothing is painted over until the paste is applied,
    // which is what lets it be moved and resized first.
    edit_geometry([&] {
        if (width != m_document.width() || height != m_document.height())
            m_document.resize(width, height, m_document.vacated(kWhite));
        install_floating(float_block(std::move(image), {}, 0, 0));
    });
    return IoResult::success();
}

}  // namespace lsp
