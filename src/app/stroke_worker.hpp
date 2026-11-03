#pragma once

#include <condition_variable>
#include <cstddef>
#include <deque>
#include <functional>
#include <mutex>
#include <thread>

#include "brushes/brush.hpp"
#include "tools/tool_context.hpp"

namespace lsp {

// Applies freehand gestures on a thread of its own, in the order they were
// given. Each step holds the document mutex while it edits, so anything else
// that reads or edits the document during a gesture must hold it too.
class StrokeWorker {
public:
    StrokeWorker(ToolContext& base, std::recursive_mutex& document_mutex);
    ~StrokeWorker();

    StrokeWorker(const StrokeWorker&) = delete;
    StrokeWorker& operator=(const StrokeWorker&) = delete;

    // Starts a gesture that paints with `brush` and `colors` throughout.
    void begin(ITool& tool, Point2f position, PointerButton button, const Brush& brush,
               const ColorPair& colors);
    void move(Point2f position);
    // End and cancel return once the gesture is fully applied or discarded.
    void end(Point2f position);
    void cancel();

    // Called on the worker's thread each time it has applied the steps given so far.
    void set_progress_listener(std::function<void()> listener);

private:
    struct Event {
        enum class Kind { Begin, Move, End, Cancel };

        Kind kind = Kind::Move;
        Point2f position;
        ITool* tool = nullptr;
        PointerButton button = PointerButton::Primary;
        Brush brush;
        ColorPair colors;
    };

    void post(Event event);
    void wait_until_idle();
    void run(std::stop_token stop);
    void apply(const Event& event);

    std::recursive_mutex& m_document_mutex;

    // Used only by the worker's thread.
    Brush m_brush;
    ColorPair m_colors;
    ToolContext m_context;
    ITool* m_tool = nullptr;

    std::mutex m_mutex;
    std::condition_variable_any m_wake;
    std::condition_variable_any m_idle;
    std::deque<Event> m_queue;
    // Steps given and not yet applied.
    std::size_t m_unfinished = 0;
    std::function<void()> m_listener;

    // Last, so the thread is stopped before anything it uses goes away.
    std::jthread m_thread;
};

}  // namespace lsp
