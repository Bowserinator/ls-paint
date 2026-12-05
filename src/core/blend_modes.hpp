#pragma once

#include "core/types.hpp"

namespace lsp {

// Erase takes away the top color's share of the base's alpha and keeps the
// base's color.
enum class BlendMode { Normal, Multiply, Erase };

using BlendFn = Rgba8 (*)(Rgba8 base, Rgba8 top, float opacity);

[[nodiscard]] BlendFn blend_fn_for(BlendMode mode);

}  // namespace lsp
