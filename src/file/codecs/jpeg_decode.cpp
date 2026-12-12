#include "file/codecs/jpeg_decode.hpp"

#include <turbojpeg.h>

#include <limits>
#include <memory>
#include <vector>

#include "core/pixel_ops.hpp"
#include "file/image_limits.hpp"

namespace lsp {
namespace {

constexpr int kRgbaChannels = 4;

struct HandleDeleter {
    void operator()(void* handle) const noexcept { tj3Destroy(handle); }
};
using Handle = std::unique_ptr<void, HandleDeleter>;

}  // namespace

std::optional<PixelBuffer> decode_jpeg(std::span<const std::uint8_t> bytes) {
    const Handle handle(tj3Init(TJINIT_DECOMPRESS));
    if (handle == nullptr) return std::nullopt;
    if (tj3DecompressHeader(handle.get(), bytes.data(), bytes.size()) != 0) return std::nullopt;

    const int width = tj3Get(handle.get(), TJPARAM_JPEGWIDTH);
    const int height = tj3Get(handle.get(), TJPARAM_JPEGHEIGHT);
    if (!within_image_limit(width, height)) return std::nullopt;
    // Only the three-component and grey files convert to RGB here.
    const int colorspace = tj3Get(handle.get(), TJPARAM_COLORSPACE);
    if (colorspace == TJCS_CMYK || colorspace == TJCS_YCCK) return std::nullopt;

    std::vector<std::uint8_t> rgba(static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * kRgbaChannels);
    if (tj3Decompress8(handle.get(), bytes.data(), bytes.size(), rgba.data(), 0, TJPF_RGBA) != 0)
        return std::nullopt;
    return pixels_from_rgba(rgba.data(), width, height);
}

}  // namespace lsp
