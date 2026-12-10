#include "engine/gl/gl_api.hpp"

namespace lsp::gl {

bool Api::load(const LookupFn& lookup, std::string* missing) {
#define LSP_GL_LOAD(Name, Result, Params)                                        \
    Name = reinterpret_cast<decltype(Name)>(lookup("gl" #Name));                 \
    if (Name == nullptr) {                                                       \
        if (missing != nullptr) *missing = "gl" #Name;                           \
        return false;                                                            \
    }
    LSP_GL_FUNCTIONS(LSP_GL_LOAD)
#undef LSP_GL_LOAD
    return true;
}

}  // namespace lsp::gl
