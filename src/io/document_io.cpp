#include "io/document_io.hpp"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <memory>
#include <new>
#include <optional>
#include <span>
#include <system_error>
#include <vector>

#if defined(_WIN32)
#include <io.h>
#else
#include <unistd.h>
#endif

#include "config.hpp"
#include "core/canvas_document.hpp"
#include "io/decoders.hpp"
#include "utils/file_open.hpp"
#include "utils/math.hpp"
#include "utils/path_text.hpp"
#include "utils/text.hpp"

#include <stb_image.h>
#include <stb_image_write.h>

namespace lsp {
namespace {

constexpr int kJpegQuality = 90;
constexpr int kRgbChannels = 3;
constexpr int kRgbaChannels = 4;

// The largest file that is read whole into memory.
constexpr std::uintmax_t kMaxFileBytes = std::uintmax_t{1} << 30;

// stb writes through a callback that cannot report failure, so the encoded
// bytes are gathered here and a failure to hold them is remembered.
struct EncodedBytes {
    std::vector<std::uint8_t> bytes;
    bool failed = false;
};

void collect_bytes(void* context, void* data, int size) {
    auto& encoded = *static_cast<EncodedBytes*>(context);
    if (encoded.failed || size <= 0) return;
    try {
        const auto* first = static_cast<const std::uint8_t*>(data);
        encoded.bytes.insert(encoded.bytes.end(), first, first + size);
    } catch (...) {
        // An exception must not unwind through stb's frames.
        encoded.failed = true;
    }
}

struct FileCloser {
    void operator()(std::FILE* file) const noexcept {
        if (file != nullptr) std::fclose(file);
    }
};
using FilePtr = std::unique_ptr<std::FILE, FileCloser>;

struct StbiFree {
    void operator()(std::uint8_t* data) const noexcept { stbi_image_free(data); }
};
using StbiPixels = std::unique_ptr<std::uint8_t, StbiFree>;

// Writes `bytes` to `file` and makes sure they reached the disk.
bool write_and_sync(std::FILE* file, const std::vector<std::uint8_t>& bytes) {
    if (std::fwrite(bytes.data(), 1, bytes.size(), file) != bytes.size()) return false;
    if (std::fflush(file) != 0) return false;
#if defined(_WIN32)
    return _commit(_fileno(file)) == 0;
#else
    return fsync(fileno(file)) == 0;
#endif
}

// Puts `bytes` at `path` without ever leaving a half-written file there: they
// go to a file beside it, which then replaces it in one step.
bool write_file_whole(const std::filesystem::path& path, const std::vector<std::uint8_t>& bytes) {
    std::filesystem::path temporary = path;
    temporary += ".part";
    {
        FilePtr file(open_file(temporary, FileMode::Write));
        if (file != nullptr) {
            const bool written = write_and_sync(file.get(), bytes);
            const bool closed = std::fclose(file.release()) == 0;
            std::error_code error;
            if (written && closed) {
                // The new file keeps the old one's permissions.
                const std::filesystem::file_status old_status = std::filesystem::status(path, error);
                if (!error && std::filesystem::exists(old_status))
                    std::filesystem::permissions(temporary, old_status.permissions(), error);
                error.clear();
                std::filesystem::rename(temporary, path, error);
                if (!error) return true;
            }
            error.clear();
            std::filesystem::remove(temporary, error);
        }
    }
    // The folder may not allow a second file: the bytes are whole in memory
    // already, so writing in place only risks what an interruption always did.
    FilePtr file(open_file(path, FileMode::Write));
    if (file == nullptr) return false;
    const bool written = write_and_sync(file.get(), bytes);
    return std::fclose(file.release()) == 0 && written;
}

// The pixel as it looks over an opaque background.
Rgba8 over_background(Rgba8 pixel, Rgba8 background) {
    const float alpha = unit_from_byte(pixel.a);
    const auto mix = [alpha](std::uint8_t top, std::uint8_t bottom) {
        return static_cast<std::uint8_t>(std::lround(top * alpha + bottom * (1.0f - alpha)));
    };
    return {mix(pixel.r, background.r), mix(pixel.g, background.g), mix(pixel.b, background.b), kChannelMax};
}

// stb_image_write takes three bytes per pixel for Bmp and Jpeg.
std::vector<std::uint8_t> to_rgb_bytes(const PixelBuffer& source, Rgba8 background) {
    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(source.width()) * source.height() * kRgbChannels);
    for (int y = 0; y < source.height(); ++y) {
        const std::span<const Rgba8> pixels = source.row(y);
        std::uint8_t* row = bytes.data() + static_cast<std::size_t>(y) * source.width() * kRgbChannels;
        for (std::size_t x = 0; x < pixels.size(); ++x) {
            const Rgba8 opaque = over_background(pixels[x], background);
            row[x * kRgbChannels] = opaque.r;
            row[x * kRgbChannels + 1] = opaque.g;
            row[x * kRgbChannels + 2] = opaque.b;
        }
    }
    return bytes;
}

// Takes the pixels stb decoded and turns them into a LoadResult.
LoadResult from_decoded(StbiPixels data, int width, int height, const std::string& description) {
    if (width <= 0 || height <= 0 || width > kMaxImageDimension || height > kMaxImageDimension)
        return {false, {}, "Image too large: " + description};

    return {true, pixels_from_rgba(data.get(), width, height), {}};
}

constexpr std::size_t kSniffSize = 16;

// The decoded picture when the bytes are a format stb cannot read.
std::optional<LoadResult> decode_other_format(const std::uint8_t* data, std::size_t size) {
    if (is_webp(data, size)) return decode_webp(data, size);
    if (is_jxl(data, size)) return decode_jxl(data, size);
    return std::nullopt;
}

// The rest of `file`, or nothing when it cannot be read whole.
std::optional<std::vector<std::uint8_t>> read_rest(std::FILE* file) {
    std::vector<std::uint8_t> bytes;
    std::uint8_t chunk[1 << 16];
    for (std::size_t count; (count = std::fread(chunk, 1, sizeof(chunk), file)) > 0;) {
        if (bytes.size() + count > kMaxFileBytes) return std::nullopt;
        bytes.insert(bytes.end(), chunk, chunk + count);
    }
    if (std::ferror(file) != 0) return std::nullopt;
    return bytes;
}

LoadResult load_file(const std::filesystem::path& path) {
    std::error_code error;
    if (!std::filesystem::is_regular_file(path, error)) return {false, {}, "Not a file: " + utf8_from_path(path)};
    if (std::filesystem::file_size(path, error) > kMaxFileBytes)
        return {false, {}, "The file is too large: " + utf8_from_path(path)};

    FilePtr file(open_file(path, FileMode::Read));
    if (file == nullptr) return {false, {}, "Cannot open: " + utf8_from_path(path)};
    std::uint8_t head[kSniffSize];
    const std::size_t head_size = std::fread(head, 1, sizeof(head), file.get());
    std::rewind(file.get());
    if (is_webp(head, head_size) || is_jxl(head, head_size)) {
        const std::optional<std::vector<std::uint8_t>> bytes = read_rest(file.get());
        if (!bytes) return {false, {}, "Cannot read: " + utf8_from_path(path)};
        if (std::optional<LoadResult> other = decode_other_format(bytes->data(), bytes->size()))
            return std::move(*other);
        return {false, {}, "Cannot decode image: " + utf8_from_path(path)};
    }

    int width = 0;
    int height = 0;
    int channels = 0;
    StbiPixels data(stbi_load_from_file(file.get(), &width, &height, &channels, kRgbaChannels));
    if (data == nullptr) return {false, {}, std::string("Cannot decode image: ") + stbi_failure_reason()};
    return from_decoded(std::move(data), width, height, utf8_from_path(path));
}

LoadResult load_memory(const void* data, std::size_t size) {
    if (size > static_cast<std::size_t>(std::numeric_limits<int>::max()))
        return {false, {}, "The image is too large"};
    if (std::optional<LoadResult> other = decode_other_format(static_cast<const std::uint8_t*>(data), size))
        return std::move(*other);
    int width = 0;
    int height = 0;
    int channels = 0;
    StbiPixels pixels(stbi_load_from_memory(static_cast<const std::uint8_t*>(data), static_cast<int>(size), &width,
                                            &height, &channels, kRgbaChannels));
    if (pixels == nullptr) return {false, {}, std::string("Cannot decode image: ") + stbi_failure_reason()};
    return from_decoded(std::move(pixels), width, height, "the pasted image");
}

}  // namespace

LoadResult load(const std::filesystem::path& path) {
    try {
        return load_file(path);
    } catch (const std::exception&) {
        return {false, {}, "Not enough memory to open: " + utf8_from_path(path)};
    }
}

LoadResult load_from_memory(const void* data, std::size_t size) {
    try {
        return load_memory(data, size);
    } catch (const std::exception&) {
        return {false, {}, "Not enough memory to read the image"};
    }
}

namespace {

bool save_document(const CanvasDocument& document, const std::filesystem::path& path, ImageFormat format,
                   std::string* error) {
    const auto fail = [error](std::string message) {
        if (error != nullptr) *error = std::move(message);
        return false;
    };

    const std::filesystem::path parent = path.parent_path();
    if (!parent.empty()) {
        std::error_code error_code;
        if (!std::filesystem::is_directory(parent, error_code))
            return fail("Directory does not exist: " + utf8_from_path(parent));
    }

    const PixelBuffer source = document.flattened();
    if (source.width() <= 0 || source.height() <= 0) return fail("Nothing to save: " + utf8_from_path(path));

    // The picture is encoded before the file is touched, so an encoder that
    // fails leaves the file that is there alone.
    EncodedBytes encoded;
    int written = 0;
    if (format == ImageFormat::Png) {
        const std::vector<Rgba8> pixels = source.contiguous_copy(source.bounds());
        written = stbi_write_png_to_func(collect_bytes, &encoded, source.width(), source.height(), kRgbaChannels,
                                         pixels.data(), source.width() * kRgbaChannels);
    } else if (format == ImageFormat::Bmp) {
        const std::vector<std::uint8_t> bytes = to_rgb_bytes(source, kWhite);
        written = stbi_write_bmp_to_func(collect_bytes, &encoded, source.width(), source.height(), kRgbChannels,
                                         bytes.data());
    } else {
        const std::vector<std::uint8_t> bytes = to_rgb_bytes(source, kWhite);
        written = stbi_write_jpg_to_func(collect_bytes, &encoded, source.width(), source.height(), kRgbChannels,
                                         bytes.data(), kJpegQuality);
    }
    if (written == 0 || encoded.failed || encoded.bytes.empty()) return fail("Failed to write " + utf8_from_path(path));
    if (!write_file_whole(path, encoded.bytes)) return fail("Cannot write " + utf8_from_path(path));
    return true;
}

}  // namespace

bool save(const CanvasDocument& document, const std::filesystem::path& path, ImageFormat format,
          std::string* error) {
    try {
        return save_document(document, path, format, error);
    } catch (const std::exception&) {
        if (error != nullptr) *error = "Not enough memory to save " + utf8_from_path(path);
        return false;
    }
}

std::optional<ImageFormat> format_from_extension(const std::filesystem::path& path) {
    const std::string extension = lowered(utf8_from_path(path.extension()));
    if (extension == ".png") return ImageFormat::Png;
    if (extension == ".bmp") return ImageFormat::Bmp;
    if (extension == ".jpg" || extension == ".jpeg") return ImageFormat::Jpeg;
    return std::nullopt;
}

const char* extension_for(ImageFormat format) {
    switch (format) {
        case ImageFormat::Png: return ".png";
        case ImageFormat::Bmp: return ".bmp";
        case ImageFormat::Jpeg: return ".jpg";
    }
    return ".png";
}

bool has_transparency(const PixelBuffer& source) {
    for (int y = 0; y < source.height(); ++y) {
        for (const Rgba8& pixel : source.row(y)) {
            if (pixel.a != kChannelMax) return true;
        }
    }
    return false;
}

PixelBuffer flatten_to_opaque(const PixelBuffer& source, Rgba8 background) {
    PixelBuffer result(source.width(), source.height());
    for (int y = 0; y < source.height(); ++y) {
        const std::span<const Rgba8> pixels = source.row(y);
        const std::span<Rgba8> out = result.row(y);
        for (std::size_t x = 0; x < pixels.size(); ++x) out[x] = over_background(pixels[x], background);
    }
    return result;
}

}  // namespace lsp
