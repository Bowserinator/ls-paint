#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>

#include "app/clipboard_images.hpp"
#include "core/canvas_document.hpp"
#include "file/codec_registry.hpp"
#include "file/filesystem.hpp"
#include "drawing/history/history_stack.hpp"

namespace lsp {

// Outcome of a file or clipboard action.
struct IoResult {
    bool ok = false;
    std::string error;

    [[nodiscard]] static IoResult success() noexcept { return {true, {}}; }
    [[nodiscard]] static IoResult failure(std::string message) { return {false, std::move(message)}; }
};

// Coordinates document creation, loading, saving, path tracking, and image decoding.
class DocumentService {
public:
    explicit DocumentService(FileSystem& files, const CodecRegistry& codecs = CodecRegistry::standard()) noexcept
        : m_files(files), m_codecs(codecs) {}

    IoResult new_document(CanvasDocument& document, HistoryStack& history);
    IoResult open_document(CanvasDocument& document, HistoryStack& history, const std::filesystem::path& path,
                           bool keep_transparency, Rgba8 flatten_background);
    IoResult save_document(CanvasDocument& document, HistoryStack& history, const std::filesystem::path& path,
                           const Codec& codec);
    IoResult save_document(CanvasDocument& document, HistoryStack& history);

    [[nodiscard]] Result<PixelBuffer> load_image_file(const std::filesystem::path& path) const;
    [[nodiscard]] std::optional<ClipboardImage> decode_pasted(std::span<const std::uint8_t> bytes) const;

    [[nodiscard]] bool has_current_path() const noexcept { return !m_current_path.empty(); }
    [[nodiscard]] bool can_save_in_place() const;
    [[nodiscard]] const CodecRegistry& codecs() const noexcept { return m_codecs; }
    [[nodiscard]] const std::filesystem::path& current_path() const noexcept { return m_current_path; }
    [[nodiscard]] std::string display_name() const;
    [[nodiscard]] std::filesystem::path default_directory() const;

private:
    FileSystem& m_files;
    const CodecRegistry& m_codecs;
    std::filesystem::path m_current_path;
};

}  // namespace lsp
