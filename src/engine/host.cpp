#include "engine/host.hpp"

#include <utility>

#include "engine/gl/gl_context.hpp"
#include "engine/gl/gl_engine.hpp"

namespace lsp {
namespace {

class GlContextSource final : public GpuContextSource {
public:
    [[nodiscard]] bool available(std::string* reason) const override {
        return gl::GlContext::create(reason) != nullptr;
    }
};

}  // namespace

EngineCreated EngineHost::create_initial(std::string_view preferred, int width, int height, Rgba8 fill) const {
    return m_registry.create(preferred, EngineRequest{width, height, fill});
}

std::unique_ptr<ICanvasEngine> EngineHost::create_shared_gpu(int width, int height, std::string* error) const {
    std::shared_ptr<gl::GlContext> context = gl::GlContext::create_sharing_current(error);
    if (!context) return nullptr;
    return GlEngine::create(width, height, kTransparent, std::move(context), error);
}

const GpuContextSource& EngineHost::gpu_context_source() {
    static const GlContextSource source;
    return source;
}

bool EngineHost::gpu_available(std::string* reason) {
    return gpu_context_source().available(reason);
}

}  // namespace lsp
