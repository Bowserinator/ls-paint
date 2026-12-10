#pragma once

#include <string>

namespace lsp {

// Source for probing GPU context availability for hardware-backed rendering.
class GpuContextSource {
public:
    virtual ~GpuContextSource() = default;
    [[nodiscard]] virtual bool available(std::string* reason = nullptr) const = 0;
};

}  // namespace lsp
