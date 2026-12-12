#include <cstdio>
#include <limits>
#include <memory>
#include <optional>
#include <vector>

#include <stb_image.h>
#include <stb_image_write.h>

#include "core/pixel_ops.hpp"
#include "file/codecs/builtin.hpp"
#include "file/codecs/jpeg_decode.hpp"
#include "file/image_limits.hpp"

namespace lsp {
namespace {

constexpr int kJpegQuality = 90;
constexpr int kRgbChannels = 3;
constexpr int kRgbaChannels = 4;

// stb writes through a callback that cannot report failure, so a failure to
// hold the encoded bytes is remembered here.
struct EncodedBytes {
    std::vector<std::uint8_t> bytes;
    bool failed = false;
};

void collect(void* context, void* data, int size) {
    auto& encoded = *static_cast<EncodedBytes*>(context);
    if (encoded.failed || size <= 0) return;
    try {
        const auto* begin = static_cast<const std::uint8_t*>(data);
        encoded.bytes.insert(encoded.bytes.end(), begin, begin + size);
    } catch (...) {
        // An exception must not unwind through stb's frames.
        encoded.failed = true;
    }
}

struct StbiFree {
    void operator()(std::uint8_t* data) const noexcept { stbi_image_free(data); }
};
using StbiPixels = std::unique_ptr<std::uint8_t, StbiFree>;

// stb_image_write takes three bytes per pixel for Bmp and Jpeg.
std::vector<std::uint8_t> to_rgb_bytes(const PixelBuffer& source) {
    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(source.width()) * source.height() * kRgbChannels);
    for (int y = 0; y < source.height(); ++y) {
        const std::span<const Rgba8> pixels = source.row(y);
        std::uint8_t* row = bytes.data() + static_cast<std::size_t>(y) * source.width() * kRgbChannels;
        for (std::size_t x = 0; x < pixels.size(); ++x) {
            const Rgba8 opaque = over_background(pixels[x], kWhite);
            row[x * kRgbChannels] = opaque.r;
            row[x * kRgbChannels + 1] = opaque.g;
            row[x * kRgbChannels + 2] = opaque.b;
        }
    }
    return bytes;
}

Result<PixelBuffer> decode_with_stb(std::span<const std::uint8_t> bytes) {
    if (bytes.size() > static_cast<std::size_t>(std::numeric_limits<int>::max()))
        return fail(ErrorCode::TooLarge, "The image is too large");
    int width = 0;
    int height = 0;
    int channels = 0;
    const StbiPixels data(stbi_load_from_memory(bytes.data(), static_cast<int>(bytes.size()), &width, &height,
                                                &channels, kRgbaChannels));
    if (data == nullptr)
        return fail(ErrorCode::Corrupt, std::string("Cannot decode image: ") + stbi_failure_reason());
    if (!within_image_limit(width, height)) return fail(ErrorCode::TooLarge);
    return pixels_from_rgba(data.get(), width, height);
}

bool starts_with(std::span<const std::uint8_t> head, std::span<const std::uint8_t> prefix) {
    return head.size() >= prefix.size() && std::equal(prefix.begin(), prefix.end(), head.begin());
}

class PngCodec final : public Codec {
public:
    [[nodiscard]] std::string_view display_name() const override { return "PNG"; }
    [[nodiscard]] std::span<const std::string_view> extensions() const override { return kExtensions; }
    [[nodiscard]] bool recognizes(std::span<const std::uint8_t> head) const override {
        static constexpr std::uint8_t kSignature[] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
        return starts_with(head, kSignature);
    }
    [[nodiscard]] Result<PixelBuffer> decode(std::span<const std::uint8_t> bytes) const override {
        return decode_with_stb(bytes);
    }
    [[nodiscard]] bool can_encode() const override { return true; }
    [[nodiscard]] Result<std::vector<std::uint8_t>> encode(const PixelBuffer& source) const override {
        const std::vector<Rgba8> pixels = source.contiguous_copy(source.bounds());
        EncodedBytes encoded;
        if (stbi_write_png_to_func(collect, &encoded, source.width(), source.height(), kRgbaChannels, pixels.data(),
                                   source.width() * kRgbaChannels) == 0 ||
            encoded.failed || encoded.bytes.empty())
            return fail(ErrorCode::IoFailed);
        return std::move(encoded.bytes);
    }

private:
    static constexpr std::string_view kExtensions[] = {".png"};
};

class BmpCodec final : public Codec {
public:
    [[nodiscard]] std::string_view display_name() const override { return "BMP"; }
    [[nodiscard]] std::span<const std::string_view> extensions() const override { return kExtensions; }
    [[nodiscard]] bool recognizes(std::span<const std::uint8_t> head) const override {
        static constexpr std::uint8_t kSignature[] = {'B', 'M'};
        return starts_with(head, kSignature);
    }
    [[nodiscard]] Result<PixelBuffer> decode(std::span<const std::uint8_t> bytes) const override {
        return decode_with_stb(bytes);
    }
    [[nodiscard]] bool can_encode() const override { return true; }
    [[nodiscard]] Result<std::vector<std::uint8_t>> encode(const PixelBuffer& source) const override {
        const std::vector<std::uint8_t> rgb = to_rgb_bytes(source);
        EncodedBytes encoded;
        if (stbi_write_bmp_to_func(collect, &encoded, source.width(), source.height(), kRgbChannels, rgb.data()) == 0 ||
            encoded.failed || encoded.bytes.empty())
            return fail(ErrorCode::IoFailed);
        return std::move(encoded.bytes);
    }

private:
    static constexpr std::string_view kExtensions[] = {".bmp"};
};

class JpegCodec final : public Codec {
public:
    [[nodiscard]] std::string_view display_name() const override { return "JPEG"; }
    [[nodiscard]] std::span<const std::string_view> extensions() const override { return kExtensions; }
    [[nodiscard]] bool recognizes(std::span<const std::uint8_t> head) const override {
        static constexpr std::uint8_t kSignature[] = {0xFF, 0xD8, 0xFF};
        return starts_with(head, kSignature);
    }
    [[nodiscard]] Result<PixelBuffer> decode(std::span<const std::uint8_t> bytes) const override {
        if (std::optional<PixelBuffer> pixels = decode_jpeg(bytes)) return std::move(*pixels);
        return decode_with_stb(bytes);
    }
    [[nodiscard]] bool can_encode() const override { return true; }
    [[nodiscard]] Result<std::vector<std::uint8_t>> encode(const PixelBuffer& source) const override {
        const std::vector<std::uint8_t> rgb = to_rgb_bytes(source);
        EncodedBytes encoded;
        if (stbi_write_jpg_to_func(collect, &encoded, source.width(), source.height(), kRgbChannels, rgb.data(),
                                   kJpegQuality) == 0 ||
            encoded.failed || encoded.bytes.empty())
            return fail(ErrorCode::IoFailed);
        return std::move(encoded.bytes);
    }

private:
    static constexpr std::string_view kExtensions[] = {".jpg", ".jpeg"};
};

class OtherImageCodec final : public Codec {
public:
    [[nodiscard]] std::string_view display_name() const override { return "Image"; }
    [[nodiscard]] std::span<const std::string_view> extensions() const override { return {}; }
    [[nodiscard]] bool recognizes(std::span<const std::uint8_t>) const override { return true; }
    [[nodiscard]] Result<PixelBuffer> decode(std::span<const std::uint8_t> bytes) const override {
        return decode_with_stb(bytes);
    }
};

}  // namespace

const Codec& png_codec() {
    static const PngCodec codec;
    return codec;
}
const Codec& bmp_codec() {
    static const BmpCodec codec;
    return codec;
}
const Codec& jpeg_codec() {
    static const JpegCodec codec;
    return codec;
}
const Codec& other_image_codec() {
    static const OtherImageCodec codec;
    return codec;
}

}  // namespace lsp
