#include "io/document_io.hpp"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <optional>
#include <span>
#include <system_error>
#include <vector>

#include "config.hpp"
#include "core/canvas_document.hpp"
#include "io/decoders.hpp"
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

// stb reads and writes through fopen, which cannot open a path outside the
// ANSI code page on Windows, so the file is opened here and handed over as a
// stream.
enum class FileMode { Read, Write };

std::FILE* open_file(const std::filesystem::path& path, FileMode mode) {
#ifdef _WIN32
    return _wfopen(path.wstring().c_str(), mode == FileMode::Read ? L"rb" : L"wb");
#else
    return std::fopen(utf8_from_path(path).c_str(), mode == FileMode::Read ? "rb" : "wb");
#endif
}

// The vendored stb_image_write wants a void callback, so a write error is
// caught by the fclose check in save() instead of here.
void write_stream(void* context, void* data, int size) {
    std::fwrite(data, 1, static_cast<std::size_t>(size), static_cast<std::FILE*>(context));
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
LoadResult from_decoded(std::uint8_t* data, int width, int height, const std::string& description) {
    if (width <= 0 || height <= 0 || width > kMaxImageDimension || height > kMaxImageDimension) {
        stbi_image_free(data);
        return {false, {}, "Image too large: " + description};
    }

    PixelBuffer pixels = pixels_from_rgba(data, width, height);
    stbi_image_free(data);
    return {true, std::move(pixels), {}};
}

constexpr std::size_t kSniffSize = 16;

// The decoded picture when the bytes are a format stb cannot read.
std::optional<LoadResult> decode_other_format(const std::uint8_t* data, std::size_t size) {
    if (is_webp(data, size)) return decode_webp(data, size);
    if (is_jxl(data, size)) return decode_jxl(data, size);
    return std::nullopt;
}

std::vector<std::uint8_t> read_rest(std::FILE* file) {
    std::vector<std::uint8_t> bytes;
    std::uint8_t chunk[1 << 16];
    for (std::size_t count; (count = std::fread(chunk, 1, sizeof(chunk), file)) > 0;)
        bytes.insert(bytes.end(), chunk, chunk + count);
    return bytes;
}

}  // namespace

LoadResult load(const std::filesystem::path& path) {
    std::error_code error;
    if (!std::filesystem::is_regular_file(path, error)) return {false, {}, "Not a file: " + utf8_from_path(path)};

    std::FILE* file = open_file(path, FileMode::Read);
    if (file == nullptr) return {false, {}, "Cannot open: " + utf8_from_path(path)};
    std::uint8_t head[kSniffSize];
    const std::size_t head_size = std::fread(head, 1, sizeof(head), file);
    std::rewind(file);
    if (is_webp(head, head_size) || is_jxl(head, head_size)) {
        const std::vector<std::uint8_t> bytes = read_rest(file);
        std::fclose(file);
        return *decode_other_format(bytes.data(), bytes.size());
    }

    int width = 0;
    int height = 0;
    int channels = 0;
    std::uint8_t* data = stbi_load_from_file(file, &width, &height, &channels, kRgbaChannels);
    std::fclose(file);
    if (data == nullptr) return {false, {}, std::string("Cannot decode image: ") + stbi_failure_reason()};
    return from_decoded(data, width, height, utf8_from_path(path));
}

LoadResult load_from_memory(const void* data, std::size_t size) {
    if (std::optional<LoadResult> other = decode_other_format(static_cast<const std::uint8_t*>(data), size))
        return std::move(*other);
    int width = 0;
    int height = 0;
    int channels = 0;
    std::uint8_t* pixels = stbi_load_from_memory(static_cast<const std::uint8_t*>(data),
                                                static_cast<int>(size), &width, &height, &channels, kRgbaChannels);
    if (pixels == nullptr) return {false, {}, std::string("Cannot decode image: ") + stbi_failure_reason()};
    return from_decoded(pixels, width, height, "the pasted image");
}

bool save(const CanvasDocument& document, const std::filesystem::path& path, ImageFormat format,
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

    const PixelBuffer& source = document.flattened();
    if (source.width() <= 0 || source.height() <= 0) return fail("Nothing to save: " + utf8_from_path(path));

    std::FILE* file = open_file(path, FileMode::Write);
    if (file == nullptr) return fail("Cannot write " + utf8_from_path(path));

    int written = 0;
    if (format == ImageFormat::Png) {
        const std::vector<Rgba8> pixels = source.contiguous_copy(source.bounds());
        written = stbi_write_png_to_func(write_stream, file, source.width(), source.height(), kRgbaChannels,
                                         pixels.data(), source.width() * kRgbaChannels);
    } else if (format == ImageFormat::Bmp) {
        const std::vector<std::uint8_t> bytes = to_rgb_bytes(source, kWhite);
        written = stbi_write_bmp_to_func(write_stream, file, source.width(), source.height(), kRgbChannels,
                                         bytes.data());
    } else {
        const std::vector<std::uint8_t> bytes = to_rgb_bytes(source, kWhite);
        written = stbi_write_jpg_to_func(write_stream, file, source.width(), source.height(), kRgbChannels,
                                         bytes.data(), kJpegQuality);
    }
    const bool closed = std::fclose(file) == 0;
    if (written == 0 || !closed) return fail("Failed to write " + utf8_from_path(path));
    return true;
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
