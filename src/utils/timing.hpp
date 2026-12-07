#pragma once

#include <chrono>
#include <cstdio>
#include <mutex>

namespace lsp::timing {

// The steps that are timed with --debug. Some contain others.
enum Step {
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
    StepCount,
};

inline constexpr const char* kNames[StepCount] = {
    "queue wait",  "lock wait",    "stroke step",  "frame",          "window wait",   "context",
    "undo reads",  "source copies", "stamps",      "stroke begin",   "stroke end",    "stroke finish",
    "undo commit", "undo before",  "undo after",   "undo compare",   "layer creation", "clip load",
    "levels",      "gpu wait",     "fill",         "canvas resize",  "undo or redo",
    "canvas snapshot", "shape preview", "shape raster", "shape commit",
};

// A step that takes this long is reported at once, in order with the rest.
inline constexpr double kSlowMs = 40.0;

using Clock = std::chrono::steady_clock;

struct Total {
    unsigned count = 0;
    double sum_ms = 0;
    double longest_ms = 0;
};

inline bool enabled = false;
inline std::mutex mutex;
inline Total totals[StepCount];

inline void add(Step step, Clock::duration spent) {
    if (!enabled) return;
    const double ms = std::chrono::duration<double, std::milli>(spent).count();
    {
        const std::lock_guard lock(mutex);
        Total& total = totals[step];
        ++total.count;
        total.sum_ms += ms;
        if (ms > total.longest_ms) total.longest_ms = ms;
    }
    if (ms >= kSlowMs) std::fprintf(stderr, "ls_paint: slow %s: %.1f ms\n", kNames[step], ms);
}

// Adds the time from its creation to its destruction.
class Scoped {
public:
    explicit Scoped(Step step) : m_step(step), m_began(Clock::now()) {}
    ~Scoped() { add(m_step, Clock::now() - m_began); }
    Scoped(const Scoped&) = delete;
    Scoped& operator=(const Scoped&) = delete;

private:
    Step m_step;
    Clock::time_point m_began;
};

// Prints what happened since the last report, and starts over.
inline void report() {
    const std::lock_guard lock(mutex);
    for (int step = 0; step < StepCount; ++step) {
        Total& total = totals[step];
        if (total.count == 0) continue;
        std::fprintf(stderr, "ls_paint: timing %s: %u times, %.2f ms on average, %.2f ms at most\n", kNames[step],
                     total.count, total.sum_ms / total.count, total.longest_ms);
        total = {};
    }
}

}  // namespace lsp::timing
