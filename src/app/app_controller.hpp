#pragma once

#include <cstdint>
#include <filesystem>
#include <mutex>
#include <new>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "app/document_service.hpp"
#include "app/input_router.hpp"
#include "app/runtime_options.hpp"
#include "drawing/brushes/brush.hpp"
#include "core/canvas_document.hpp"
#include "core/pixel_ops.hpp"
#include "engine/host.hpp"
#include "file/codec_registry.hpp"
#include "file/native_filesystem.hpp"
#include "drawing/history/history_stack.hpp"
#include "platform/clipboard.hpp"
#include "drawing/selection/selection_ops.hpp"
#include "drawing/tools/tool_context.hpp"
#include "drawing/tools/tool_registry.hpp"
#include "util/diag/log.hpp"

namespace lsp {

class AppController {
public:
    // The canvas starts on the processor; a shared GPU backend can replace it once ready.
    explicit AppController(RuntimeOptions options = {});

    [[nodiscard]] const RuntimeOptions& options() const noexcept { return m_options; }
    [[nodiscard]] Telemetry& telemetry() noexcept { return m_telemetry; }
    // What went wrong with the engine that was asked for, once. Empty when nothing did.
    [[nodiscard]] std::optional<EngineNotice> take_engine_notice() { return std::exchange(m_engine_notice, std::nullopt); }

    [[nodiscard]] bool adopt_shared_gpu(std::string* error = nullptr);
    [[nodiscard]] TextureHandle read_display_texture(int level);
    [[nodiscard]] TextureHandle read_art_texture();
    [[nodiscard]] TextureHandle read_display_texture_async(int level);
    [[nodiscard]] TextureHandle read_art_texture_async();
    void wait_texture_sync(const TextureHandle& handle);
    void release_retired_textures();

    [[nodiscard]] CanvasDocument& document() noexcept { return m_document; }
    [[nodiscard]] HistoryStack& history() noexcept { return m_history; }
    [[nodiscard]] InputRouter& input() noexcept { return m_router; }
    // Held by anything that reads or edits the document while a freehand gesture may be running.
    [[nodiscard]] std::recursive_mutex& document_mutex() noexcept { return m_document_mutex; }
    [[nodiscard]] Brush& brush() noexcept { return m_brush; }
    [[nodiscard]] ColorPair& colors() noexcept { return m_colors; }
    [[nodiscard]] ShapeOptions& shape_options() noexcept { return m_shape_options; }
    [[nodiscard]] TextOptions& text_options() noexcept { return m_text_options; }
    [[nodiscard]] ToolContext& context() noexcept { return m_context; }
    [[nodiscard]] const ToolRegistry& tools() const noexcept { return m_registry; }
    [[nodiscard]] ITool* tool(ToolId id) const noexcept { return m_registry.find(id); }
    [[nodiscard]] std::optional<ToolDescriptor> tool_descriptor(ToolId id) const { return m_registry.describe(id); }
    [[nodiscard]] ToolInteraction tool_interaction(ToolId id) const;
    [[nodiscard]] SelectionTool* selection_tool() const noexcept { return m_registry.selection_tool(); }
    [[nodiscard]] ShapeTool* shape_tool() const noexcept { return m_registry.shape_tool(); }
    [[nodiscard]] TextTool* text_tool() const noexcept { return m_registry.text_tool(); }
    void set_card_pictures(bool on);
    void set_selection_shape(SelectionShape shape) noexcept { m_selection_shape = shape; }

    void resize_canvas(int width, int height, Rgba8 fill);
    // Draws a committed text box into the active layer as one history entry.
    void commit_text(Point2f origin, std::string_view text, Rgba8 color, std::optional<RectI> box = std::nullopt,
                     std::span<const TextStyle> styles = {});
    void crop_to_selection();
    void rotate(CanvasDocument::Rotation rotation);
    void flip_horizontal();
    void flip_vertical();
    // Stretches and then shears the selection's contents, or the whole image when nothing is selected.
    void resize_and_skew(int width, int height, float horizontal_degrees, float vertical_degrees,
                         Rgba8 fill);

    void undo();
    void redo();

    void select_all();
    void invert_selection();
    void clear_selection();
    void set_transparent_selection(bool on);
    [[nodiscard]] bool transparent_selection() const noexcept { return m_transparent_selection; }
    void refresh_transparent_color();
    void set_keep_transparency(bool on) noexcept { m_keep_transparency = on; }
    [[nodiscard]] bool keep_transparency() const noexcept { return m_keep_transparency; }

    void copy_selection();
    void cut_selection();
    void delete_selection_contents();
    void invert_colors();
    void paste_clipboard();
    void transform_selection_contents(ContentTransform transform);
    [[nodiscard]] const ClipboardContent& clipboard() const noexcept { return m_clipboard; }
    [[nodiscard]] bool is_own_copy(const PixelBuffer& image) const;
    bool discard_floating();

    // Document lifecycle operations. Each leaves the document untouched on failure.
    IoResult new_document();
    IoResult open_document(const std::filesystem::path& path);
    IoResult save_document(const std::filesystem::path& path, const Codec& codec);
    IoResult save_document();
    [[nodiscard]] bool has_current_path() const noexcept { return m_documents.has_current_path(); }
    [[nodiscard]] bool can_save_in_place() const { return m_documents.can_save_in_place(); }
    [[nodiscard]] const CodecRegistry& codecs() const noexcept { return m_documents.codecs(); }
    [[nodiscard]] std::optional<ClipboardImage> decode_pasted(std::span<const std::uint8_t> bytes) const;
    [[nodiscard]] std::optional<PixelBuffer> read_system_clipboard(std::string* error) const;
    [[nodiscard]] const std::filesystem::path& current_path() const noexcept { return m_documents.current_path(); }
    [[nodiscard]] std::string display_name() const { return m_documents.display_name(); }
    [[nodiscard]] std::filesystem::path default_directory() const { return m_documents.default_directory(); }

    IoResult copy_to_clipboard();
    IoResult paste_from_file(const std::filesystem::path& path);
    IoResult paste_image(PixelBuffer image);

private:
    void commit_selection_contents();
    void install_floating(FloatingContents contents);
    void push_geometry_edit(PixelBuffer before, SelectionMask selection_before);
    void push_selection_edit(SelectionEdit edit);
    template <typename ChangeFn>
    void edit_geometry(ChangeFn change, bool must_change = false) {
        commit_selection_contents();
        try {
            PixelBuffer before = m_document.snapshot();
            SelectionMask selection_before = m_document.selection();
            const std::uint64_t generation = m_document.generation();
            change();
            if (must_change && m_document.generation() == generation) return;
            push_geometry_edit(std::move(before), std::move(selection_before));
        } catch (const std::bad_alloc&) {
            LSP_LOG_ERROR("not enough memory for that change");
        }
    }
    [[nodiscard]] Rgba8 vacated_fill() const;
    [[nodiscard]] RectI copy_source_rect() const;
    [[nodiscard]] PixelBuffer copy_selected_block();
    struct LiftSource {
        PixelBuffer pixels;
        Point2i origin;
    };
    [[nodiscard]] LiftSource lift_source() const;
    void send_to_system_clipboard(PixelBuffer image);
    void erase_selected(PixelBuffer block);

    RuntimeOptions m_options;
    NativeFileSystem m_files;
    DocumentService m_documents;
    EngineHost m_engines;
    Telemetry m_telemetry;
    std::optional<EngineNotice> m_engine_notice;
    CanvasDocument m_document;
    HistoryStack m_history;
    Brush m_brush;
    ColorPair m_colors;
    ClipboardContent m_clipboard;
    PixelBuffer m_system_copy;
    bool m_transparent_selection = false;
    bool m_keep_transparency = false;
    SelectionShape m_selection_shape = SelectionShape::Rectangular;
    ShapeOptions m_shape_options;
    TextOptions m_text_options;
    ToolContext m_context;
    ToolRegistry m_registry;
    mutable std::recursive_mutex m_document_mutex;
    InputRouter m_router;
};

}  // namespace lsp
