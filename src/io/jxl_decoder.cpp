#include <memory>
#include <string>
#include <vector>

#include <jxl/decode.h>

#include "config.hpp"
#include "io/decoders.hpp"

namespace lsp {
namespace {

constexpr std::uint32_t kRgbaChannels = 4;

LoadResult failure(std::string message) { return {false, {}, std::move(message)}; }

struct DecoderDeleter {
    void operator()(JxlDecoder* decoder) const { JxlDecoderDestroy(decoder); }
};

}  // namespace

bool is_jxl(const std::uint8_t* data, std::size_t size) {
    const JxlSignature signature = JxlSignatureCheck(data, size);
    return signature == JXL_SIG_CODESTREAM || signature == JXL_SIG_CONTAINER;
}

LoadResult decode_jxl(const std::uint8_t* data, std::size_t size) {
    const std::unique_ptr<JxlDecoder, DecoderDeleter> decoder(JxlDecoderCreate(nullptr));
    if (!decoder) return failure("The JPEG XL file is not valid");
    if (JxlDecoderSubscribeEvents(decoder.get(), JXL_DEC_BASIC_INFO | JXL_DEC_FULL_IMAGE) != JXL_DEC_SUCCESS ||
        JxlDecoderSetUnpremultiplyAlpha(decoder.get(), JXL_TRUE) != JXL_DEC_SUCCESS ||
        JxlDecoderSetInput(decoder.get(), data, size) != JXL_DEC_SUCCESS)
        return failure("The JPEG XL file is not valid");
    JxlDecoderCloseInput(decoder.get());

    const JxlPixelFormat format{kRgbaChannels, JXL_TYPE_UINT8, JXL_NATIVE_ENDIAN, 0};
    int width = 0;
    int height = 0;
    std::vector<std::uint8_t> bytes;
    for (;;) {
        switch (JxlDecoderProcessInput(decoder.get())) {
            case JXL_DEC_BASIC_INFO: {
                JxlBasicInfo info;
                if (JxlDecoderGetBasicInfo(decoder.get(), &info) != JXL_DEC_SUCCESS)
                    return failure("The JPEG XL file is not valid");
                // The size is given before the image is turned upright.
                const bool turned = info.orientation >= JXL_ORIENT_TRANSPOSE;
                const std::uint32_t across = turned ? info.ysize : info.xsize;
                const std::uint32_t down = turned ? info.xsize : info.ysize;
                if (across == 0 || down == 0 || across > static_cast<std::uint32_t>(kMaxImageDimension) ||
                    down > static_cast<std::uint32_t>(kMaxImageDimension))
                    return failure("The image is larger than the canvas limit");
                width = static_cast<int>(across);
                height = static_cast<int>(down);
                break;
            }
            case JXL_DEC_NEED_IMAGE_OUT_BUFFER: {
                std::size_t needed = 0;
                if (JxlDecoderImageOutBufferSize(decoder.get(), &format, &needed) != JXL_DEC_SUCCESS ||
                    needed != static_cast<std::size_t>(width) * height * kRgbaChannels)
                    return failure("The JPEG XL file is not valid");
                bytes.resize(needed);
                if (JxlDecoderSetImageOutBuffer(decoder.get(), &format, bytes.data(), bytes.size()) != JXL_DEC_SUCCESS)
                    return failure("The JPEG XL file is not valid");
                break;
            }
            case JXL_DEC_FULL_IMAGE:
                // The picture is only whole once an output buffer of the right
                // size was given for it.
                if (width <= 0 || height <= 0 ||
                    bytes.size() != static_cast<std::size_t>(width) * height * kRgbaChannels)
                    return failure("The JPEG XL file is not valid");
                return {true, pixels_from_rgba(bytes.data(), width, height), {}};
            case JXL_DEC_NEED_MORE_INPUT: return failure("The JPEG XL file is not valid");
            case JXL_DEC_SUCCESS: return failure("The JPEG XL file is not valid");
            case JXL_DEC_ERROR: return failure("The JPEG XL file is not valid");
            default: break;
        }
    }
}

}  // namespace lsp
