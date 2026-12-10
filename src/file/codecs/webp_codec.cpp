#include <cstring>
#include <memory>

#include <webp/decode.h>
#include <webp/demux.h>

#include "core/pixel_ops.hpp"
#include "file/codecs/builtin.hpp"
#include "file/image_limits.hpp"

namespace lsp {
namespace {

constexpr std::size_t kRiffHeaderSize = 12;

Error invalid() { return Error{ErrorCode::Corrupt, "The WebP file is not valid"}; }

struct WebPFreer {
    void operator()(std::uint8_t* pixels) const { WebPFree(pixels); }
};

struct AnimDecoderDeleter {
    void operator()(WebPAnimDecoder* decoder) const { WebPAnimDecoderDelete(decoder); }
};

Result<PixelBuffer> decode_first_frame(const std::uint8_t* data, std::size_t size) {
    WebPAnimDecoderOptions options;
    if (!WebPAnimDecoderOptionsInit(&options)) return std::unexpected(invalid());
    options.color_mode = MODE_RGBA;
    options.use_threads = 0;

    const WebPData input{data, size};
    const std::unique_ptr<WebPAnimDecoder, AnimDecoderDeleter> decoder(WebPAnimDecoderNew(&input, &options));
    if (!decoder) return std::unexpected(invalid());

    WebPAnimInfo info;
    std::uint8_t* frame = nullptr;
    int timestamp = 0;
    if (!WebPAnimDecoderGetInfo(decoder.get(), &info) ||
        !WebPAnimDecoderGetNext(decoder.get(), &frame, &timestamp) || frame == nullptr)
        return std::unexpected(invalid());
    const int width = static_cast<int>(info.canvas_width);
    const int height = static_cast<int>(info.canvas_height);
    if (!within_image_limit(width, height)) return fail(ErrorCode::TooLarge);
    return pixels_from_rgba(frame, width, height);
}

class WebPCodec final : public Codec {
public:
    [[nodiscard]] std::string_view display_name() const override { return "WebP"; }
    [[nodiscard]] std::span<const std::string_view> extensions() const override { return kExtensions; }

    [[nodiscard]] bool recognizes(std::span<const std::uint8_t> head) const override {
        return head.size() >= kRiffHeaderSize && std::memcmp(head.data(), "RIFF", 4) == 0 &&
               std::memcmp(head.data() + 8, "WEBP", 4) == 0;
    }

    // An animation gives its first frame.
    [[nodiscard]] Result<PixelBuffer> decode(std::span<const std::uint8_t> bytes) const override {
        WebPBitstreamFeatures features;
        if (WebPGetFeatures(bytes.data(), bytes.size(), &features) != VP8_STATUS_OK) return std::unexpected(invalid());
        if (!within_image_limit(features.width, features.height)) return fail(ErrorCode::TooLarge);
        if (features.has_animation) return decode_first_frame(bytes.data(), bytes.size());

        int width = 0;
        int height = 0;
        const std::unique_ptr<std::uint8_t, WebPFreer> pixels(
            WebPDecodeRGBA(bytes.data(), bytes.size(), &width, &height));
        if (!pixels) return std::unexpected(invalid());
        return pixels_from_rgba(pixels.get(), width, height);
    }

private:
    static constexpr std::string_view kExtensions[] = {".webp"};
};

}  // namespace

const Codec& webp_codec() {
    static const WebPCodec codec;
    return codec;
}

}  // namespace lsp
