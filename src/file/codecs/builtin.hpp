#pragma once

#include "file/codec.hpp"

namespace lsp {

// The formats the program ships with. Each lives in its own file.
[[nodiscard]] const Codec& png_codec();
[[nodiscard]] const Codec& bmp_codec();
[[nodiscard]] const Codec& jpeg_codec();
// Whatever else the image library reads. It claims every file, so it is the
// last one asked.
[[nodiscard]] const Codec& other_image_codec();
[[nodiscard]] const Codec& webp_codec();
[[nodiscard]] const Codec& jxl_codec();

}  // namespace lsp
