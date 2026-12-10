#include "app/document_service.hpp"

#include <system_error>
#include <utility>

#include "core/limits.hpp"
#include "core/pixel_ops.hpp"
#include "file/image_io.hpp"
#include "platform/path_text.hpp"

namespace lsp {

IoResult DocumentService::new_document(CanvasDocument& document, HistoryStack& history) {
    document.restore(PixelBuffer(kDefaultCanvasWidth, kDefaultCanvasHeight, kWhite));
    document.set_transparent_background(false);
    history.clear();
    m_current_path.clear();
    return IoResult::success();
}

IoResult DocumentService::open_document(CanvasDocument& document, HistoryStack& history,
                                        const std::filesystem::path& path, bool keep_transparency,
                                        Rgba8 flatten_background) {
    Result<PixelBuffer> loaded = load_image(m_files, m_codecs, path);
    if (!loaded) return IoResult::failure(loaded.error().detail);
    if (loaded->width() > kMaxCanvasDimension || loaded->height() > kMaxCanvasDimension)
        return IoResult::failure("Image is larger than the canvas limit: " + utf8_from_path(path));
    const bool transparent = keep_transparency && has_transparency(*loaded);
    document.restore(keep_transparency ? std::move(*loaded) : flatten_to_opaque(*loaded, flatten_background));
    document.set_transparent_background(transparent);
    history.clear();
    m_current_path = path;
    return IoResult::success();
}

IoResult DocumentService::save_document(CanvasDocument& document, HistoryStack& history,
                                        const std::filesystem::path& path, const Codec& codec) {
    (void)document.flush();
    const PixelBuffer picture = document.flattened();
    if (const Result<void> saved = save_image(m_files, codec, picture, path); !saved)
        return IoResult::failure(saved.error().detail);
    m_current_path = path;
    history.mark_clean();
    return IoResult::success();
}

IoResult DocumentService::save_document(CanvasDocument& document, HistoryStack& history) {
    if (!has_current_path()) return IoResult::failure("No file name yet");
    const Codec* codec = m_codecs.writer_for_path(m_current_path);
    if (codec == nullptr) return IoResult::failure("Unknown file extension: " + utf8_from_path(m_current_path));
    return save_document(document, history, m_current_path, *codec);
}

Result<PixelBuffer> DocumentService::load_image_file(const std::filesystem::path& path) const {
    return load_image(m_files, m_codecs, path);
}

std::optional<ClipboardImage> DocumentService::decode_pasted(std::span<const std::uint8_t> bytes) const {
    Result<PixelBuffer> decoded = decode_image(m_codecs, bytes, "the pasted image");
    if (!decoded) return std::nullopt;
    return clipboard_image_from(*decoded);
}

bool DocumentService::can_save_in_place() const {
    return has_current_path() && m_codecs.writer_for_path(m_current_path) != nullptr;
}

std::string DocumentService::display_name() const {
    return has_current_path() ? utf8_from_path(m_current_path.filename()) : "untitled";
}

std::filesystem::path DocumentService::default_directory() const {
    if (has_current_path()) {
        const std::filesystem::path parent = m_current_path.parent_path();
        if (!parent.empty()) return parent;
    }
    std::error_code error;
    std::filesystem::path current = std::filesystem::current_path(error);
    return error ? std::filesystem::path{} : current;
}

}  // namespace lsp
