#pragma once

#include <cstdint>
#include <filesystem>
#include <span>
#include <string_view>

#include "core/pixel_buffer.hpp"
#include "file/codec_registry.hpp"
#include "file/filesystem.hpp"

namespace lsp {

// Decodes encoded image bytes to straight RGBA8. `what` names the source for
// the message when the picture is too large.
[[nodiscard]] Result<PixelBuffer> decode_image(const CodecRegistry& codecs, std::span<const std::uint8_t> bytes,
                                               std::string_view what);

// Reads and decodes an image file.
[[nodiscard]] Result<PixelBuffer> load_image(const FileSystem& files, const CodecRegistry& codecs,
                                             const std::filesystem::path& path);

// Writes the flattened picture. Alpha is dropped for the formats that have none.
[[nodiscard]] Result<void> save_image(FileSystem& files, const Codec& codec, const PixelBuffer& picture,
                                      const std::filesystem::path& path);

}  // namespace lsp
