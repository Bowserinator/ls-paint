#include "util/diag/log.hpp"

#include <atomic>
#include <cstdarg>
#include <cstdio>

namespace lsp::log {

namespace {

std::atomic<Sink> g_sink{nullptr};

void write_to_standard_error(Level, const char* message) {
    std::fprintf(stderr, "ls_paint: %s\n", message);
}

}  // namespace

void set_sink(Sink sink) noexcept {
    g_sink.store(sink, std::memory_order_release);
}

void write(Level level, const char* format, ...) {
    // A fixed buffer keeps this usable from a crash handler.
    char message[1024];
    std::va_list arguments;
    va_start(arguments, format);
    std::vsnprintf(message, sizeof(message), format, arguments);
    va_end(arguments);
    const Sink sink = g_sink.load(std::memory_order_acquire);
    (sink != nullptr ? sink : write_to_standard_error)(level, message);
}

}  // namespace lsp::log
