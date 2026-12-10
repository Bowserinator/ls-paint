#pragma once

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "core/document/engine_port.hpp"
#include "util/registry.hpp"

namespace lsp {

// What went wrong with the engine that was asked for, for the user interface
// to word.
struct EngineNotice {
    enum class Code { Unavailable };
    Code code = Code::Unavailable;
    std::string detail;
};

struct EngineRequest {
    int width = 0;
    int height = 0;
    Rgba8 fill = kWhite;
};

struct EngineCreated {
    std::unique_ptr<ICanvasEngine> engine;
    std::optional<EngineNotice> notice;
};

// The name that asks for the best engine that works.
inline constexpr std::string_view kAutoEngine = "auto";

// Makes an engine, or returns null and says why it could not.
using EngineFactory = std::function<std::unique_ptr<ICanvasEngine>(const EngineRequest&, std::string& reason)>;

class EngineRegistry {
public:
    using Providers = ProviderRegistry<EngineFactory>;

    explicit EngineRegistry(std::vector<Providers::Entry> entries) : m_providers(std::move(entries)) {}

    // The engines this program ships with.
    [[nodiscard]] static const EngineRegistry& standard();

    [[nodiscard]] bool knows(std::string_view name) const noexcept { return m_providers.contains(name); }

    // The engine called `name`, or the best one that works for kAutoEngine.
    // One that cannot be made is replaced by the next best and the reason is
    // reported in the notice.
    [[nodiscard]] EngineCreated create(std::string_view name, const EngineRequest& request) const;

private:
    Providers m_providers;
};

}  // namespace lsp
