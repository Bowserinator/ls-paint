#pragma once

#include <cstddef>
#include <optional>

namespace lsp {

// Bytes of physical memory that can be taken without pushing other memory out
// to disk, or nothing when the system does not say.
[[nodiscard]] std::optional<std::size_t> available_memory_bytes();

}  // namespace lsp
