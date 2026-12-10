#include "app/runtime_options.hpp"

#include <optional>

#include "engine/registry.hpp"
#include "platform/env.hpp"
#include "util/diag/log.hpp"

namespace lsp {

RuntimeOptions read_runtime_options() {
    RuntimeOptions options;
    options.trace = env_value("LSP_TRACE").has_value();
    options.debug = env_value("LS_DEBUG") == std::optional<std::string>("1");
    const std::optional<std::string> name = env_value("LS_CANVAS_BACKEND");
    LSP_LOG_INFO("LS_CANVAS_BACKEND=%s", name ? name->c_str() : "(unset)");
    if (!name) return options;
    // The graphics card engine used to go by the name of the API it draws with.
    const std::string wanted = *name == "opengl" ? "gl" : *name;
    if (EngineRegistry::standard().knows(wanted)) {
        options.engine = wanted;
    } else {
        LSP_LOG_WARN("unknown canvas engine \"%s\", using the best one", name->c_str());
    }
    return options;
}

}  // namespace lsp
