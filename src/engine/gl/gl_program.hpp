#pragma once

#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>

#include "engine/gl/gl_context.hpp"

namespace lsp::gl {

// A pair of shaders linked into something the card can draw with.
class GlProgram {
public:
    // Returns null and sets `error` when the shaders do not build.
    [[nodiscard]] static std::unique_ptr<GlProgram> create(GlContext& context, const char* vertex_source,
                                                           const char* fragment_source,
                                                           std::string* error = nullptr);
    ~GlProgram();

    GlProgram(const GlProgram&) = delete;
    GlProgram& operator=(const GlProgram&) = delete;

    // Makes the program the one that drawing uses. The caller holds the context.
    void use() const;
    // Where a uniform of the program lives, or -1 when it has none by that name.
    // The caller holds the context.
    [[nodiscard]] Int uniform(std::string_view name) const;

private:
    struct StringHash {
        using is_transparent = void;

        [[nodiscard]] std::size_t operator()(std::string_view value) const noexcept {
            return std::hash<std::string_view>{}(value);
        }
    };

    explicit GlProgram(GlContext& context) : m_context(context) {}

    GlContext& m_context;
    UInt m_id = 0;
    mutable std::unordered_map<std::string, Int, StringHash, std::equal_to<>> m_uniforms;
};

}  // namespace lsp::gl
