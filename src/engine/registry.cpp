#include "engine/registry.hpp"

#include <utility>

#include "engine/cpu/cpu_engine.hpp"
#include "engine/gl/gl_engine.hpp"
#include "util/diag/log.hpp"

namespace lsp {

const EngineRegistry& EngineRegistry::standard() {
    static const EngineRegistry registry({
        {"gl", 100,
         EngineFactory([](const EngineRequest& request, std::string& reason) -> std::unique_ptr<ICanvasEngine> {
             return GlEngine::create(request.width, request.height, request.fill, &reason);
         })},
        {"cpu", 0,
         EngineFactory([](const EngineRequest& request, std::string&) -> std::unique_ptr<ICanvasEngine> {
             return std::make_unique<CpuEngine>(request.width, request.height, request.fill);
         })},
    });
    return registry;
}

EngineCreated EngineRegistry::create(std::string_view name, const EngineRequest& request) const {
    EngineCreated created;
    for (const Providers::Entry* entry : m_providers.by_preference(name == kAutoEngine ? std::string_view() : name)) {
        std::string reason;
        if (std::unique_ptr<ICanvasEngine> engine = entry->provider(request, reason)) {
            created.engine = std::move(engine);
            return created;
        }
        LSP_LOG_WARN("the %.*s canvas is not available (%s)", static_cast<int>(entry->name.size()),
                     entry->name.data(), reason.c_str());
        if (!created.notice) created.notice = EngineNotice{EngineNotice::Code::Unavailable, std::move(reason)};
    }
    return created;
}

}  // namespace lsp
