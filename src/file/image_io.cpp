#include "file/image_io.hpp"

#include <exception>

#include "platform/path_text.hpp"

namespace lsp {
namespace {

Result<PixelBuffer> decode_bytes(const CodecRegistry& codecs, std::span<const std::uint8_t> bytes,
                                 std::string_view what) {
    Result<PixelBuffer> decoded = codecs.decode(bytes);
    if (!decoded && decoded.error().code == ErrorCode::TooLarge)
        decoded.error().detail = "Image too large: " + std::string(what);
    return decoded;
}

Result<void> save_encoded(FileSystem& files, const Codec& codec, const PixelBuffer& picture,
                          const std::filesystem::path& path);

}  // namespace

Result<PixelBuffer> decode_image(const CodecRegistry& codecs, std::span<const std::uint8_t> bytes,
                                 std::string_view what) {
    try {
        return decode_bytes(codecs, bytes, what);
    } catch (const std::exception&) {
        return fail(ErrorCode::TooLarge, "Not enough memory to read the image");
    }
}

Result<PixelBuffer> load_image(const FileSystem& files, const CodecRegistry& codecs,
                               const std::filesystem::path& path) {
    try {
        if (!files.is_regular_file(path)) return fail(ErrorCode::NotFound, "Not a file: " + utf8_from_path(path));
        Result<std::vector<std::uint8_t>> bytes = files.read_file(path);
        if (!bytes) return std::unexpected(std::move(bytes.error()));
        return decode_bytes(codecs, *bytes, utf8_from_path(path));
    } catch (const std::exception&) {
        return fail(ErrorCode::TooLarge, "Not enough memory to open: " + utf8_from_path(path));
    }
}

Result<void> save_image(FileSystem& files, const Codec& codec, const PixelBuffer& picture,
                        const std::filesystem::path& path) {
    try {
        return save_encoded(files, codec, picture, path);
    } catch (const std::exception&) {
        return fail(ErrorCode::TooLarge, "Not enough memory to save " + utf8_from_path(path));
    }
}

namespace {

Result<void> save_encoded(FileSystem& files, const Codec& codec, const PixelBuffer& picture,
                          const std::filesystem::path& path) {
    const std::filesystem::path parent = path.parent_path();
    if (!parent.empty() && !files.is_directory(parent))
        return fail(ErrorCode::NotFound, "Directory does not exist: " + utf8_from_path(parent));
    if (picture.width() <= 0 || picture.height() <= 0)
        return fail(ErrorCode::InvalidArgument, "Nothing to save: " + utf8_from_path(path));
    if (!codec.can_encode()) return fail(ErrorCode::Unsupported, "This format cannot be written");

    Result<std::vector<std::uint8_t>> bytes = codec.encode(picture);
    if (!bytes) return fail(ErrorCode::IoFailed, "Failed to write " + utf8_from_path(path));
    return files.write_file(path, *bytes);
}

}  // namespace

}  // namespace lsp
