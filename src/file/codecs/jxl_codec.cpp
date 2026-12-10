#include <memory>
#include <vector>

#include <jxl/decode.h>

#include "core/pixel_ops.hpp"
#include "file/codecs/builtin.hpp"
#include "file/image_limits.hpp"

namespace lsp {
namespace {

constexpr std::uint32_t kRgbaChannels = 4;

Error invalid() { return Error{ErrorCode::Corrupt, "The JPEG XL file is not valid"}; }

struct DecoderDeleter {
    void operator()(JxlDecoder* decoder) const { JxlDecoderDestroy(decoder); }
};

class JxlCodec final : public Codec {
public:
    [[nodiscard]] std::string_view display_name() const override { return "JPEG XL"; }
    [[nodiscard]] std::span<const std::string_view> extensions() const override { return kExtensions; }

    [[nodiscard]] bool recognizes(std::span<const std::uint8_t> head) const override {
        const JxlSignature signature = JxlSignatureCheck(head.data(), head.size());
        return signature == JXL_SIG_CODESTREAM || signature == JXL_SIG_CONTAINER;
    }

    // An animation gives its first frame.
    [[nodiscard]] Result<PixelBuffer> decode(std::span<const std::uint8_t> bytes) const override {
        const std::unique_ptr<JxlDecoder, DecoderDeleter> decoder(JxlDecoderCreate(nullptr));
        if (!decoder) return std::unexpected(invalid());
        if (JxlDecoderSubscribeEvents(decoder.get(), JXL_DEC_BASIC_INFO | JXL_DEC_FULL_IMAGE) != JXL_DEC_SUCCESS ||
            JxlDecoderSetUnpremultiplyAlpha(decoder.get(), JXL_TRUE) != JXL_DEC_SUCCESS ||
            JxlDecoderSetInput(decoder.get(), bytes.data(), bytes.size()) != JXL_DEC_SUCCESS)
            return std::unexpected(invalid());
        JxlDecoderCloseInput(decoder.get());

        const JxlPixelFormat format{kRgbaChannels, JXL_TYPE_UINT8, JXL_NATIVE_ENDIAN, 0};
        int width = 0;
        int height = 0;
        std::vector<std::uint8_t> pixels;
        for (;;) {
            switch (JxlDecoderProcessInput(decoder.get())) {
                case JXL_DEC_BASIC_INFO: {
                    JxlBasicInfo info;
                    if (JxlDecoderGetBasicInfo(decoder.get(), &info) != JXL_DEC_SUCCESS)
                        return std::unexpected(invalid());
                    // The size is given before the image is turned upright.
                    const bool turned = info.orientation >= JXL_ORIENT_TRANSPOSE;
                    const std::uint32_t across = turned ? info.ysize : info.xsize;
                    const std::uint32_t down = turned ? info.xsize : info.ysize;
                    if (!within_image_limit(across, down)) return fail(ErrorCode::TooLarge);
                    width = static_cast<int>(across);
                    height = static_cast<int>(down);
                    break;
                }
                case JXL_DEC_NEED_IMAGE_OUT_BUFFER: {
                    std::size_t needed = 0;
                    if (JxlDecoderImageOutBufferSize(decoder.get(), &format, &needed) != JXL_DEC_SUCCESS ||
                        needed != static_cast<std::size_t>(width) * height * kRgbaChannels)
                        return std::unexpected(invalid());
                    pixels.resize(needed);
                    if (JxlDecoderSetImageOutBuffer(decoder.get(), &format, pixels.data(), pixels.size()) !=
                        JXL_DEC_SUCCESS)
                        return std::unexpected(invalid());
                    break;
                }
                case JXL_DEC_FULL_IMAGE:
                    // The picture is only whole once an output buffer of the right
                    // size was given for it.
                    if (width <= 0 || height <= 0 ||
                        pixels.size() != static_cast<std::size_t>(width) * height * kRgbaChannels)
                        return std::unexpected(invalid());
                    return pixels_from_rgba(pixels.data(), width, height);
                case JXL_DEC_NEED_MORE_INPUT:
                case JXL_DEC_SUCCESS:
                case JXL_DEC_ERROR: return std::unexpected(invalid());
                default: break;
            }
        }
    }

private:
    static constexpr std::string_view kExtensions[] = {".jxl"};
};

}  // namespace

const Codec& jxl_codec() {
    static const JxlCodec codec;
    return codec;
}

}  // namespace lsp
