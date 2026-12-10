#pragma once

namespace lsp::log {

enum class Level { Debug, Info, Warning, Error };

// Receives every message that is logged. Called from any thread.
using Sink = void (*)(Level level, const char* message);

// Replaces where messages go; null restores the default, which writes them to
// the standard error output. Meant to be set once at start-up.
void set_sink(Sink sink) noexcept;

#if defined(__GNUC__) || defined(__clang__)
#define LSP_LOG_FORMAT(format_index) __attribute__((format(printf, format_index, format_index + 1)))
#else
#define LSP_LOG_FORMAT(format_index)
#endif

void write(Level level, const char* format, ...) LSP_LOG_FORMAT(2);

#undef LSP_LOG_FORMAT

}  // namespace lsp::log

// The message is a printf format string.
#define LSP_LOG_DEBUG(...) ::lsp::log::write(::lsp::log::Level::Debug, __VA_ARGS__)
#define LSP_LOG_INFO(...) ::lsp::log::write(::lsp::log::Level::Info, __VA_ARGS__)
#define LSP_LOG_WARN(...) ::lsp::log::write(::lsp::log::Level::Warning, __VA_ARGS__)
#define LSP_LOG_ERROR(...) ::lsp::log::write(::lsp::log::Level::Error, __VA_ARGS__)
