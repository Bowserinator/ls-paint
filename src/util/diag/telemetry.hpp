#pragma once

#include <atomic>
#include <chrono>
#include <mutex>

#include "util/diag/log.hpp"

namespace lsp {

// The steps that are timed with --debug. Some contain others.
enum class Step {
    QueueWait,    // From the pointer event until the stroke thread starts on it
    LockWait,     // The stroke thread waiting for the document
    Stroke,       // The stroke thread applying one event
    Frame,        // The window taking the canvas for a frame
    WindowWait,   // The window waiting for the document
    Context,      // Taking the graphics context for a step
    Undo,         // Starting the reads that keep what a step overwrites
    Capture,      // Copying the squares a step is about to change
    Stamps,       // Painting the stamps of a step, including the two above
    Begin,        // The event that starts a stroke
    End,          // The event that finishes a stroke, including the two below
    Finish,       // The graphics part of finishing a stroke
    Commit,       // Working out what a stroke changed, for undo
    UndoBefore,   // Collecting the squares as they were
    UndoAfter,    // Reading the squares as they are
    UndoCompare,  // Comparing the two
    Layers,       // Making a canvas-sized texture
    Clip,         // Loading the selection into a texture
    Levels,       // Averaging the canvas down for a frame
    GpuWait,      // Waiting for the graphics card before a frame
    Fill,         // A flood fill
    Resize,       // Changing the size of the canvas
    UndoApply,    // Undoing or redoing a step
    Snapshot,     // Reading the whole canvas back
    ShapePreview, // Painting the preview of a shape
    ShapeRaster,  // Painting a finished shape into a copy of the canvas
    ShapeCommit,  // Putting a finished shape on the canvas, including the one above
    Count,
};

// How long the steps take, kept while it is switched on.
class Telemetry {
public:
    using Clock = std::chrono::steady_clock;

    // A telemetry that is never switched on, for whatever has none of its own.
    [[nodiscard]] static Telemetry& off() {
        static Telemetry never;
        return never;
    }

    void enable() noexcept { m_enabled.store(true, std::memory_order_relaxed); }
    [[nodiscard]] bool enabled() const noexcept { return m_enabled.load(std::memory_order_relaxed); }

    // Adds a step that took `spent`. One that takes this long is reported at
    // once, in order with the rest.
    void add(Step step, Clock::duration spent) {
        if (!enabled()) return;
        const double ms = std::chrono::duration<double, std::milli>(spent).count();
        {
            const std::lock_guard lock(m_mutex);
            Total& total = m_totals[static_cast<std::size_t>(step)];
            ++total.count;
            total.sum_ms += ms;
            if (ms > total.longest_ms) total.longest_ms = ms;
        }
        if (ms >= kSlowMs) LSP_LOG_DEBUG("slow %s: %.1f ms", name_of(step), ms);
    }

    // How many times the step ran since the last report.
    [[nodiscard]] unsigned count(Step step) const {
        const std::lock_guard lock(m_mutex);
        return m_totals[static_cast<std::size_t>(step)].count;
    }

    // Prints what happened since the last report, and starts over.
    void report() {
        const std::lock_guard lock(m_mutex);
        for (std::size_t step = 0; step < kSteps; ++step) {
            Total& total = m_totals[step];
            if (total.count == 0) continue;
            LSP_LOG_DEBUG("timing %s: %u times, %.2f ms on average, %.2f ms at most",
                          name_of(static_cast<Step>(step)), total.count, total.sum_ms / total.count,
                          total.longest_ms);
            total = {};
        }
    }

private:
    static constexpr std::size_t kSteps = static_cast<std::size_t>(Step::Count);
    static constexpr double kSlowMs = 40.0;

    struct Total {
        unsigned count = 0;
        double sum_ms = 0;
        double longest_ms = 0;
    };

    [[nodiscard]] static const char* name_of(Step step) {
        static constexpr const char* kNames[kSteps] = {
            "queue wait",  "lock wait",    "stroke step",  "frame",          "window wait",   "context",
            "undo reads",  "source copies", "stamps",      "stroke begin",   "stroke end",    "stroke finish",
            "undo commit", "undo before",  "undo after",   "undo compare",   "layer creation", "clip load",
            "levels",      "gpu wait",     "fill",         "canvas resize",  "undo or redo",
            "canvas snapshot", "shape preview", "shape raster", "shape commit",
        };
        return kNames[static_cast<std::size_t>(step)];
    }

    std::atomic<bool> m_enabled{false};
    mutable std::mutex m_mutex;
    Total m_totals[kSteps];
};

// Adds the time from its creation to its destruction.
class Scoped {
public:
    Scoped(Telemetry& telemetry, Step step) : m_telemetry(telemetry), m_step(step), m_began(Telemetry::Clock::now()) {}
    ~Scoped() { m_telemetry.add(m_step, Telemetry::Clock::now() - m_began); }
    Scoped(const Scoped&) = delete;
    Scoped& operator=(const Scoped&) = delete;

private:
    Telemetry& m_telemetry;
    Step m_step;
    Telemetry::Clock::time_point m_began;
};

}  // namespace lsp
