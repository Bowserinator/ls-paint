#include <memory>
#include <string>

#include <webp/decode.h>
#include <webp/demux.h>

#include "config.hpp"
#include "io/decoders.hpp"

namespace lsp {
namespace {

constexpr std::size_t kRiffHeaderSize = 12;

LoadResult failure(std::string message) { return {false, {}, std::move(message)}; }

bool within_limit(int width, int height) {
    return width > 0 && height > 0 && width <= kMaxImageDimension && height <= kMaxImageDimension;
}

struct WebPFreer {
    void operator()(std::uint8_t* pixels) const { WebPFree(pixels); }
};

struct AnimDecoderDeleter {
    void operator()(WebPAnimDecoder* decoder) const { WebPAnimDecoderDelete(decoder); }
};

LoadResult decode_first_frame(const std::uint8_t* data, std::size_t size) {
    WebPAnimDecoderOptions options;
    if (!WebPAnimDecoderOptionsInit(&options)) return failure("Cannot decode image: WebP decoder mismatch");
    options.color_mode = MODE_RGBA;
    options.use_threads = 0;

    const WebPData input{data, size};
    const std::unique_ptr<WebPAnimDecoder, AnimDecoderDeleter> decoder(WebPAnimDecoderNew(&input, &options));
    if (!decoder) return failure("Cannot decode image: the WebP animation is damaged");

    WebPAnimInfo info;
    std::uint8_t* frame = nullptr;
    int timestamp = 0;
    if (!WebPAnimDecoderGetInfo(decoder.get(), &info) ||
        !WebPAnimDecoderGetNext(decoder.get(), &frame, &timestamp) || frame == nullptr)
        return failure("Cannot decode image: the WebP animation has no frames");
    const int width = static_cast<int>(info.canvas_width);
    const int height = static_cast<int>(info.canvas_height);
    if (!within_limit(width, height)) return failure("Image too large");
    return {true, pixels_from_rgba(frame, width, height), {}};
}

}  // namespace

bool is_webp(const std::uint8_t* data, std::size_t size) {
    return size >= kRiffHeaderSize && std::memcmp(data, "RIFF", 4) == 0 && std::memcmp(data + 8, "WEBP", 4) == 0;
}

LoadResult decode_webp(const std::uint8_t* data, std::size_t size) {
    WebPBitstreamFeatures features;
    if (WebPGetFeatures(data, size, &features) != VP8_STATUS_OK)
        return failure("Cannot decode image: not a valid WebP file");
    if (!within_limit(features.width, features.height)) return failure("Image too large");
    if (features.has_animation) return decode_first_frame(data, size);

    int width = 0;
    int height = 0;
    const std::unique_ptr<std::uint8_t, WebPFreer> pixels(WebPDecodeRGBA(data, size, &width, &height));
    if (!pixels) return failure("Cannot decode image: the WebP data is damaged");
    return {true, pixels_from_rgba(pixels.get(), width, height), {}};
}

}  // namespace lsp
