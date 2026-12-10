#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace lsp {

// A picture as straight (non-premultiplied) RGBA8, rows tightly packed.
struct ClipboardImage {
    int width = 0;
    int height = 0;
    std::vector<std::uint8_t> rgba;

    friend bool operator==(const ClipboardImage&, const ClipboardImage&) = default;
};

// Turns the bytes of an encoded image into its pixels, or nothing when they
// are not one.
using ImageBytesDecoder = std::function<std::optional<ClipboardImage>(std::span<const std::uint8_t>)>;

// The system clipboard.
class Clipboard {
public:
    // Puts `image` on the clipboard. False when it cannot be locked.
    [[nodiscard]] static bool set_image(const ClipboardImage& image);
    // Puts `image` on the clipboard without waiting for the system to take it.
    // Until it has landed, get_image() and has_image() already report it.
    static void set_image_async(ClipboardImage image);
    // Returns once every image given to set_image_async() has been written.
    static void finish_writes();
    // Reads an image off the clipboard, using `decode` for one that comes as
    // encoded bytes. Nullopt when there is none, or when a side of the image is
    // over `max_dimension`, which `error` then explains.
    [[nodiscard]] static std::optional<ClipboardImage> get_image(const ImageBytesDecoder& decode, int max_dimension,
                                                                 std::string* error = nullptr);
    // True when the clipboard advertises an image, whether or not it can be read.
    [[nodiscard]] static bool has_image();
    static void invalidate_cache();
};

}  // namespace lsp
