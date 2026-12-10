#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>

#include "engine/gl/platform/gl_platform.hpp"

struct __GLsync;

namespace lsp::gl {

using Enum = unsigned int;
using UInt = unsigned int;
using Int = int;
using SizeI = int;
using Float = float;
using Bitfield = unsigned int;
using Boolean = unsigned char;
using UByte = unsigned char;
using Char = char;
using UInt64 = std::uint64_t;
using Sync = __GLsync*;

inline constexpr Enum kNoError = 0;
inline constexpr Enum kVersion = 0x1F02;
inline constexpr Enum kVendor = 0x1F00;
inline constexpr Enum kRenderer = 0x1F01;
inline constexpr Enum kMaxTextureSize = 0x0D33;
inline constexpr Enum kDither = 0x0BD0;
inline constexpr Enum kScissorTest = 0x0C11;
inline constexpr Enum kTexture0 = 0x84C0;
inline constexpr Enum kUnpackAlignment = 0x0CF5;
inline constexpr Enum kPackAlignment = 0x0D05;
inline constexpr Enum kTexture2D = 0x0DE1;
inline constexpr Enum kTextureMagFilter = 0x2800;
inline constexpr Enum kTextureMinFilter = 0x2801;
inline constexpr Enum kTextureWrapS = 0x2802;
inline constexpr Enum kTextureWrapT = 0x2803;
inline constexpr Enum kNearest = 0x2600;
inline constexpr Enum kClampToEdge = 0x812F;
inline constexpr Enum kRed = 0x1903;
inline constexpr Enum kR8 = 0x8229;
inline constexpr Enum kRgba = 0x1908;
inline constexpr Enum kRgba8 = 0x8058;
inline constexpr Enum kUnsignedByte = 0x1401;
inline constexpr Enum kFramebuffer = 0x8D40;
inline constexpr Enum kReadFramebuffer = 0x8CA8;
inline constexpr Enum kDrawFramebuffer = 0x8CA9;
inline constexpr Enum kColorAttachment0 = 0x8CE0;
inline constexpr Enum kFramebufferComplete = 0x8CD5;
inline constexpr Bitfield kColorBufferBit = 0x00004000;
inline constexpr Enum kTriangleStrip = 0x0005;
inline constexpr Enum kVertexShader = 0x8B31;
inline constexpr Enum kFragmentShader = 0x8B30;
inline constexpr Enum kCompileStatus = 0x8B81;
inline constexpr Enum kLinkStatus = 0x8B82;
inline constexpr Enum kInfoLogLength = 0x8B84;
inline constexpr Enum kBlend = 0x0BE2;
inline constexpr Enum kFuncAdd = 0x8006;
inline constexpr Enum kMax = 0x8008;
inline constexpr Enum kAnySamplesPassed = 0x8C2F;
inline constexpr Enum kQueryResult = 0x8866;
inline constexpr Enum kPixelPackBuffer = 0x88EB;
inline constexpr Enum kStreamRead = 0x88E1;
inline constexpr Bitfield kMapReadBit = 0x0001;
inline constexpr Enum kSyncGpuCommandsComplete = 0x9117;
inline constexpr Bitfield kSyncFlushCommandsBit = 0x00000001;
inline constexpr UInt64 kTimeoutIgnored = 0xFFFFFFFFFFFFFFFFull;

// Every function the canvas needs, as name, result and parameters.
#define LSP_GL_FUNCTIONS(X)                                                                       \
    X(GetString, const UByte*, (Enum name))                                                       \
    X(GetIntegerv, void, (Enum name, Int * values))                                               \
    X(GetError, Enum, ())                                                                         \
    X(Viewport, void, (Int x, Int y, SizeI width, SizeI height))                                  \
    X(Enable, void, (Enum capability))                                                            \
    X(Disable, void, (Enum capability))                                                           \
    X(Scissor, void, (Int x, Int y, SizeI width, SizeI height))                                   \
    X(ColorMask, void, (Boolean red, Boolean green, Boolean blue, Boolean alpha))                 \
    X(ClearColor, void, (Float red, Float green, Float blue, Float alpha))                        \
    X(Clear, void, (Bitfield mask))                                                               \
    X(PixelStorei, void, (Enum name, Int value))                                                  \
    X(Flush, void, ())                                                                            \
    X(Finish, void, ())                                                                           \
    X(FenceSync, Sync, (Enum condition, Bitfield flags))                                          \
    X(WaitSync, void, (Sync sync, Bitfield flags, UInt64 timeout))                                \
    X(ClientWaitSync, Enum, (Sync sync, Bitfield flags, UInt64 timeout))                          \
    X(DeleteSync, void, (Sync sync))                                                              \
    X(GenTextures, void, (SizeI count, UInt * textures))                                          \
    X(DeleteTextures, void, (SizeI count, const UInt* textures))                                  \
    X(ActiveTexture, void, (Enum unit))                                                           \
    X(BindTexture, void, (Enum target, UInt texture))                                             \
    X(TexParameteri, void, (Enum target, Enum name, Int value))                                   \
    X(TexImage2D, void, (Enum target, Int level, Int internal_format, SizeI width, SizeI height,  \
                         Int border, Enum format, Enum type, const void* pixels))                 \
    X(TexSubImage2D, void, (Enum target, Int level, Int x, Int y, SizeI width, SizeI height,      \
                            Enum format, Enum type, const void* pixels))                          \
    X(ReadPixels, void, (Int x, Int y, SizeI width, SizeI height, Enum format, Enum type,         \
                         void* pixels))                                                           \
    X(GenFramebuffers, void, (SizeI count, UInt * framebuffers))                                  \
    X(DeleteFramebuffers, void, (SizeI count, const UInt* framebuffers))                          \
    X(BindFramebuffer, void, (Enum target, UInt framebuffer))                                     \
    X(FramebufferTexture2D, void, (Enum target, Enum attachment, Enum texture_target,             \
                                   UInt texture, Int level))                                      \
    X(CheckFramebufferStatus, Enum, (Enum target))                                                \
    X(BlitFramebuffer, void, (Int src_x0, Int src_y0, Int src_x1, Int src_y1, Int dst_x0,         \
                              Int dst_y0, Int dst_x1, Int dst_y1, Bitfield mask, Enum filter))    \
    X(CreateShader, UInt, (Enum type))                                                            \
    X(ShaderSource, void, (UInt shader, SizeI count, const Char* const* sources, const Int* lengths)) \
    X(CompileShader, void, (UInt shader))                                                         \
    X(GetShaderiv, void, (UInt shader, Enum name, Int * values))                                  \
    X(GetShaderInfoLog, void, (UInt shader, SizeI capacity, SizeI * length, Char * log))          \
    X(DeleteShader, void, (UInt shader))                                                          \
    X(CreateProgram, UInt, ())                                                                    \
    X(AttachShader, void, (UInt program, UInt shader))                                            \
    X(LinkProgram, void, (UInt program))                                                          \
    X(GetProgramiv, void, (UInt program, Enum name, Int * values))                                \
    X(GetProgramInfoLog, void, (UInt program, SizeI capacity, SizeI * length, Char * log))        \
    X(DeleteProgram, void, (UInt program))                                                        \
    X(UseProgram, void, (UInt program))                                                           \
    X(GetUniformLocation, Int, (UInt program, const Char* name))                                  \
    X(Uniform1i, void, (Int location, Int value))                                                 \
    X(Uniform1f, void, (Int location, Float value))                                               \
    X(Uniform2f, void, (Int location, Float x, Float y))                                          \
    X(Uniform2i, void, (Int location, Int x, Int y))                                              \
    X(Uniform4i, void, (Int location, Int x, Int y, Int z, Int w))                                \
    X(Uniform4iv, void, (Int location, SizeI count, const Int* values))                           \
    X(Uniform4f, void, (Int location, Float x, Float y, Float z, Float w))                        \
    X(BlendEquation, void, (Enum mode))                                                           \
    X(GenQueries, void, (SizeI count, UInt * queries))                                            \
    X(DeleteQueries, void, (SizeI count, const UInt* queries))                                    \
    X(BeginQuery, void, (Enum target, UInt query))                                                \
    X(EndQuery, void, (Enum target))                                                              \
    X(GetQueryObjectuiv, void, (UInt query, Enum name, UInt * value))                             \
    X(GenBuffers, void, (SizeI count, UInt * buffers))                                            \
    X(DeleteBuffers, void, (SizeI count, const UInt* buffers))                                    \
    X(BindBuffer, void, (Enum target, UInt buffer))                                               \
    X(BufferData, void, (Enum target, std::ptrdiff_t size, const void* data, Enum usage))         \
    X(MapBufferRange, void*, (Enum target, std::ptrdiff_t offset, std::ptrdiff_t length, Bitfield access)) \
    X(UnmapBuffer, Boolean, (Enum target))                                                        \
    X(GenVertexArrays, void, (SizeI count, UInt * arrays))                                        \
    X(DeleteVertexArrays, void, (SizeI count, const UInt* arrays))                                \
    X(BindVertexArray, void, (UInt array))                                                        \
    X(DrawArraysInstanced, void, (Enum mode, Int first, SizeI count, SizeI instances))            \
    X(DrawArrays, void, (Enum mode, Int first, SizeI count))

// The OpenGL entry points, looked up from the current context.
struct Api {
#define LSP_GL_MEMBER(Name, Result, Params) Result(LSP_GL_APIENTRY* Name) Params = nullptr;
    LSP_GL_FUNCTIONS(LSP_GL_MEMBER)
#undef LSP_GL_MEMBER

    using LookupFn = std::function<void*(const char* name)>;

    // Looks up every function through `lookup`. On failure `missing` names the
    // first one that could not be found.
    [[nodiscard]] bool load(const LookupFn& lookup, std::string* missing);
};

}  // namespace lsp::gl
