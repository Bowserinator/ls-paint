#include "app/app_controller.hpp"

#include <algorithm>
#include <cmath>

#include "app/clipboard_images.hpp"
#include "core/limits.hpp"
#include "drawing/history/commands/canvas_resize_command.hpp"
#include "drawing/history/commands/paint_stroke_command.hpp"
#include "drawing/history/commands/selection_edit_command.hpp"
#include "platform/clipboard.hpp"
#include "drawing/selection/selection_ops.hpp"
#include "drawing/tools/shape_tool.hpp"
#include "drawing/tools/stroke_recorder.hpp"
#include "drawing/tools/text_tool.hpp"

namespace lsp {

namespace {

std::unique_ptr<ICanvasEngine> start_engine(const EngineHost& engines, std::optional<EngineNotice>& notice) {
    EngineCreated created = engines.create_initial("cpu", kDefaultCanvasWidth, kDefaultCanvasHeight, kWhite);
    notice = std::move(created.notice);
    return std::move(created.engine);
}

}  // namespace

AppController::AppController(RuntimeOptions options)
    : m_options(std::move(options)),
      m_documents(m_files),
      m_document(start_engine(m_engines, m_engine_notice)),
      m_history(m_document),
      m_context{m_document, m_history, m_brush, m_colors, m_selection_shape, m_shape_options, m_text_options},
      m_router(m_registry, m_context, m_document_mutex) {
    m_document.set_telemetry(m_telemetry);
}

bool AppController::adopt_shared_gpu(std::string* error) {
    const std::lock_guard lock(m_document_mutex);
    std::unique_ptr<ICanvasEngine> backend = m_engines.create_shared_gpu(m_document.width(), m_document.height(), error);
    if (!backend) return false;
    m_document.replace_engine(std::move(backend));
    return true;
}

TextureHandle AppController::read_display_texture(int level) {
    const std::lock_guard lock(m_document_mutex);
    TextureExport* exported = m_document.engine().texture_export();
    return exported != nullptr ? exported->texture(level) : TextureHandle{};
}

TextureHandle AppController::read_art_texture() {
    const std::lock_guard lock(m_document_mutex);
    TextureExport* exported = m_document.engine().texture_export();
    return exported != nullptr ? exported->art_texture() : TextureHandle{};
}

TextureHandle AppController::read_display_texture_async(int level) {
    const std::lock_guard lock(m_document_mutex);
    TextureExport* exported = m_document.engine().texture_export();
    return exported != nullptr ? exported->texture_async(level) : TextureHandle{};
}

TextureHandle AppController::read_art_texture_async() {
    const std::lock_guard lock(m_document_mutex);
    TextureExport* exported = m_document.engine().texture_export();
    return exported != nullptr ? exported->art_texture_async() : TextureHandle{};
}

void AppController::wait_texture_sync(const TextureHandle& handle) {
    const std::lock_guard lock(m_document_mutex);
    TextureExport* exported = m_document.engine().texture_export();
    if (exported != nullptr) exported->wait_texture_sync(handle);
}

void AppController::release_retired_textures() {
    const std::lock_guard lock(m_document_mutex);
    TextureExport* exported = m_document.engine().texture_export();
    if (exported != nullptr) exported->release_retired_textures();
}

ToolInteraction AppController::tool_interaction(ToolId id) const {
    const std::lock_guard lock(m_document_mutex);
    const ITool* found = m_registry.find(id);
    return found != nullptr ? found->interaction() : ToolInteraction{};
}

void AppController::set_card_pictures(bool on) {
    const std::lock_guard lock(m_document_mutex);
    if (ShapeTool* shape = m_registry.shape_tool()) shape->set_card_pictures(on);
}

void AppController::commit_text(Point2f origin, std::string_view text, Rgba8 color, std::optional<RectI> box,
                                std::span<const TextStyle> styles) {
    const std::lock_guard lock(m_document_mutex);
    if (text.empty()) return;
    RectI area = text_draw_bounds(origin, text, m_text_options, styles).intersected(m_document.bounds());
    if (box) area = area.intersected(*box);
    const SelectionMask& selection = m_document.selection();
    if (selection.active() && !selection.empty()) area = area.intersected(selection.bounds());
    if (area.empty()) return;

    PixelBuffer block = m_document.read_block(area);
    if (block.width() != area.width || block.height() != area.height) return;
    raster::Target target{block, &selection, {area.x, area.y}};
    SelectionMask cut;
    if (box) {
        cut = SelectionMask(m_document.width(), m_document.height());
        cut.fill_rect(*box);
        cut.intersect(selection);
        target.clip = &cut;
    }
    StrokeRecorder recorder(m_document);
    const RectI touched = draw_text(target, origin, text, m_text_options, color, styles);
    if (touched.empty()) return;
    m_document.write_block({area.x, area.y}, block);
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
    const RectI before = contents_footprint(m_document.floating());
    const RectI position = contents.position;
    const RegionMask mask = contents.mask;
    m_document.floating() = std::move(contents);
    m_document.selection().clear();
    m_document.selection().replace_region(position, mask);
    m_document.mark_dirty(before.united(contents_footprint(m_document.floating())));
}

void AppController::undo() {
    const std::lock_guard lock(m_document_mutex);
    // A shape still waiting to be painted has its own edits to step back first.
    if (ShapeTool* shape = m_registry.shape_tool(); shape != nullptr && shape->undo_pending(m_context)) return;
    m_history.undo();
}

void AppController::redo() {
    const std::lock_guard lock(m_document_mutex);
    m_history.redo();
}

void AppController::select_all() {
    const std::lock_guard lock(m_document_mutex);
    commit_selection_contents();
    SelectionEdit edit;
    edit.mask_before = m_document.selection();
    m_document.selection().fill_rect(m_document.bounds());
    edit.mask_after = m_document.selection();
    push_selection_edit(std::move(edit));
}

void AppController::invert_selection() {
    const std::lock_guard lock(m_document_mutex);
    commit_selection_contents();
    SelectionEdit edit;
    edit.mask_before = m_document.selection();
    m_document.selection().invert();
    edit.mask_after = m_document.selection();
    push_selection_edit(std::move(edit));
}

void AppController::clear_selection() {
    const std::lock_guard lock(m_document_mutex);
    commit_selection_contents();
    SelectionEdit edit;
    edit.mask_before = m_document.selection();
    m_document.selection().clear();
    edit.mask_after = m_document.selection();
    push_selection_edit(std::move(edit));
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
    Clipboard::set_image_async(clipboard_image_from(m_system_copy));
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

    const PixelBuffer before = m_document.read_block(region);
    if (before.width() != region.width || before.height() != region.height) return;
    PixelBuffer pixels = before;
    lsp::invert_colors(pixels, m_document.selection(), region, {region.x, region.y});
    m_document.write_block({region.x, region.y}, pixels);
    PixelDelta delta = PixelDelta::between_region(before, pixels, {region.x, region.y});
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
    return m_documents.new_document(m_document, m_history);
}

IoResult AppController::open_document(const std::filesystem::path& path) {
    const std::lock_guard lock(m_document_mutex);
    return m_documents.open_document(m_document, m_history, path, m_keep_transparency,
                                     m_colors.ink(PointerButton::Secondary));
}

IoResult AppController::save_document(const std::filesystem::path& path, const Codec& codec) {
    const std::lock_guard lock(m_document_mutex);
    return m_documents.save_document(m_document, m_history, path, codec);
}

IoResult AppController::save_document() {
    const std::lock_guard lock(m_document_mutex);
    return m_documents.save_document(m_document, m_history);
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

std::optional<ClipboardImage> AppController::decode_pasted(std::span<const std::uint8_t> bytes) const {
    return m_documents.decode_pasted(bytes);
}

std::optional<PixelBuffer> AppController::read_system_clipboard(std::string* error) const {
    std::optional<ClipboardImage> image = Clipboard::get_image(
        [this](std::span<const std::uint8_t> bytes) { return decode_pasted(bytes); }, kMaxImageDimension, error);
    if (!image) return std::nullopt;
    return pixels_from_clipboard(*image);
}

IoResult AppController::paste_from_file(const std::filesystem::path& path) {
    const std::lock_guard lock(m_document_mutex);
    Result<PixelBuffer> loaded = m_documents.load_image_file(path);
    if (!loaded) return IoResult::failure(loaded.error().detail);
    return paste_image(std::move(*loaded));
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
