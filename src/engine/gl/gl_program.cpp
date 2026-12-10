#include "engine/gl/gl_program.hpp"

#include <vector>

namespace lsp::gl {

namespace {

std::string log_of(const Api& api, UInt object, bool shader) {
    Int length = 0;
    if (shader) {
        api.GetShaderiv(object, kInfoLogLength, &length);
    } else {
        api.GetProgramiv(object, kInfoLogLength, &length);
    }
    if (length <= 1) return {};
    std::vector<Char> text(static_cast<std::size_t>(length));
    if (shader) {
        api.GetShaderInfoLog(object, length, nullptr, text.data());
    } else {
        api.GetProgramInfoLog(object, length, nullptr, text.data());
    }
    return std::string(text.data());
}

// Returns 0 and sets `error` when the shader does not compile.
UInt compile(const Api& api, const char* header, Enum type, const char* source, std::string* error) {
    const UInt shader = api.CreateShader(type);
    const char* parts[] = {header, source};
    api.ShaderSource(shader, 2, parts, nullptr);
    api.CompileShader(shader);
    Int status = 0;
    api.GetShaderiv(shader, kCompileStatus, &status);
    if (status != 0) return shader;
    if (error != nullptr) *error = "a shader did not compile: " + log_of(api, shader, true);
    api.DeleteShader(shader);
    return 0;
}

}  // namespace

std::unique_ptr<GlProgram> GlProgram::create(GlContext& context, const char* vertex_source,
                                             const char* fragment_source, std::string* error) {
    const GlContext::Scope scope(context);
    if (!scope.ok()) {
        if (error != nullptr) *error = "the OpenGL context could not be made current";
        return nullptr;
    }
    const Api& api = context.api();
    // The canvas computes in whole numbers held exactly, which on OpenGL ES
    // needs the highest precision asked for.
    const char* header = context.is_es() ? "#version 300 es\nprecision highp float;\nprecision highp int;\n"
                                           "precision highp sampler2D;\n"
                                         : "#version 330 core\n";
    const UInt vertex = compile(api, header, kVertexShader, vertex_source, error);
    if (vertex == 0) return nullptr;
    const UInt fragment = compile(api, header, kFragmentShader, fragment_source, error);
    if (fragment == 0) {
        api.DeleteShader(vertex);
        return nullptr;
    }

    const UInt id = api.CreateProgram();
    api.AttachShader(id, vertex);
    api.AttachShader(id, fragment);
    api.LinkProgram(id);
    api.DeleteShader(vertex);
    api.DeleteShader(fragment);
    Int status = 0;
    api.GetProgramiv(id, kLinkStatus, &status);
    if (status == 0) {
        if (error != nullptr) *error = "a shader program did not link: " + log_of(api, id, false);
        api.DeleteProgram(id);
        return nullptr;
    }

    std::unique_ptr<GlProgram> program(new GlProgram(context));
    program->m_id = id;
    return program;
}

GlProgram::~GlProgram() {
    if (m_id == 0) return;
    const GlContext::Scope scope(m_context);
    if (scope.ok()) m_context.api().DeleteProgram(m_id);
}

void GlProgram::use() const {
    m_context.api().UseProgram(m_id);
}

Int GlProgram::uniform(const char* name) const {
    const GlContext::Scope scope(m_context);
    if (!scope.ok()) return -1;
    const auto known = m_uniforms.find(name);
    if (known != m_uniforms.end()) return known->second;
    const Int location = m_context.api().GetUniformLocation(m_id, name);
    m_uniforms.emplace(name, location);
    return location;
}

}  // namespace lsp::gl
