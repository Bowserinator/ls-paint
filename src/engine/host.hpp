#pragma once

#include <memory>
#include <string>
#include <string_view>

#include "core/document/engine_port.hpp"
#include "engine/gpu_context.hpp"
#include "engine/registry.hpp"
#include "util/types.hpp"

namespace lsp {

// Coordinates canvas engine initialization and upgrading to shared GPU resources.
class EngineHost {
public:
    explicit EngineHost(const EngineRegistry& registry = EngineRegistry::standard()) noexcept
        : m_registry(registry) {}

    [[nodiscard]] EngineCreated create_initial(std::string_view preferred = kAutoEngine, int width = 0,
                                               int height = 0, Rgba8 fill = kWhite) const;

    [[nodiscard]] std::unique_ptr<ICanvasEngine> create_shared_gpu(int width, int height,
                                                                   std::string* error = nullptr) const;

    [[nodiscard]] static const GpuContextSource& gpu_context_source();
    [[nodiscard]] static bool gpu_available(std::string* reason = nullptr);

private:
    const EngineRegistry& m_registry;
};

}  // namespace lsp
