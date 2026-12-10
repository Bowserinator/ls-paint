#include "app/stroke_worker.hpp"

#include <chrono>
#include <thread>
#include <utility>

#include "util/diag/telemetry.hpp"

namespace lsp {

namespace {

// The longest a step waits for a window that asked for the document.
constexpr std::chrono::milliseconds kWindowGrace{5};

}  // namespace

StrokeWorker::StrokeWorker(ToolContext& base, std::recursive_mutex& document_mutex)
    : m_document_mutex(document_mutex),
      m_context{base.document, base.history, m_brush, m_colors, base.shape, base.shape_options,
                base.text_options},
      m_thread([this](std::stop_token stop) { run(stop); }) {}

StrokeWorker::~StrokeWorker() = default;

void StrokeWorker::begin(ITool& tool, Point2f position, PointerButton button, const Brush& brush,
                         const ColorPair& colors) {
    Event event;
    event.kind = Event::Kind::Begin;
    event.position = position;
    event.tool = &tool;
    event.button = button;
    event.brush = brush;
    event.colors = colors;
    post(std::move(event));
}

void StrokeWorker::move(Point2f position) {
    Event event;
    event.kind = Event::Kind::Move;
    event.position = position;
    post(std::move(event));
}

void StrokeWorker::end(Point2f position) {
    Event event;
    event.kind = Event::Kind::End;
    event.position = position;
    post(std::move(event));
    wait_until_idle();
}

void StrokeWorker::cancel() {
    Event event;
    event.kind = Event::Kind::Cancel;
    post(std::move(event));
    wait_until_idle();
}

void StrokeWorker::set_progress_listener(std::function<void()> listener) {
    const std::lock_guard lock(m_mutex);
    m_listener = std::move(listener);
}

void StrokeWorker::post(Event event) {
    {
        const std::lock_guard lock(m_mutex);
        event.posted = Telemetry::Clock::now();
        m_queue.push_back(std::move(event));
        ++m_unfinished;
    }
    m_wake.notify_one();
}

void StrokeWorker::wait_until_idle() {
    std::unique_lock lock(m_mutex);
    m_idle.wait(lock, [this] { return m_unfinished == 0; });
}

void StrokeWorker::run(std::stop_token stop) {
    std::unique_lock lock(m_mutex);
    while (m_wake.wait(lock, stop, [this] { return !m_queue.empty(); })) {
        std::deque<Event> batch;
        batch.swap(m_queue);
        lock.unlock();

        // The mutex is taken per step, so a reader waits for one step at most.
        for (const Event& event : batch) {
            {
                const Telemetry::Clock::time_point asked = Telemetry::Clock::now();
                m_context.document.telemetry().add(Step::QueueWait, asked - event.posted);
                const std::lock_guard document(m_document_mutex);
                const Telemetry::Clock::time_point started = Telemetry::Clock::now();
                m_context.document.telemetry().add(Step::LockWait, started - asked);
                try {
                    apply(event);
                } catch (...) {
                    abandon_gesture();
                }
                m_context.document.telemetry().add(Step::Stroke, Telemetry::Clock::now() - started);
            }
            const Telemetry::Clock::time_point until = Telemetry::Clock::now() + kWindowGrace;
            while (m_window_waiting && Telemetry::Clock::now() < until) std::this_thread::yield();
        }

        lock.lock();
        m_unfinished -= batch.size();
        const std::function<void()> listener = m_listener;
        lock.unlock();
        m_idle.notify_all();
        if (listener) listener();
        lock.lock();
    }
}

void StrokeWorker::abandon_gesture() noexcept {
    // The rest of the gesture's steps find no tool and do nothing, and the
    // count of unfinished steps still goes down, so a waiting window is let go.
    ITool* tool = std::exchange(m_tool, nullptr);
    if (tool == nullptr) return;
    try {
        (void)tool->on_cancel(m_context);
    } catch (...) {
    }
}

void StrokeWorker::apply(const Event& event) {
    switch (event.kind) {
        case Event::Kind::Begin: {
            const Scoped timed(m_context.document.telemetry(), Step::Begin);
            m_brush = event.brush;
            m_colors = event.colors;
            m_tool = event.tool;
            m_context.commit_selection();
            m_tool->on_pointer_down(m_context, event.position, event.button);
            break;
        }
        case Event::Kind::Move:
            if (m_tool) m_tool->on_pointer_move(m_context, event.position);
            break;
        case Event::Kind::End: {
            const Scoped timed(m_context.document.telemetry(), Step::End);
            if (m_tool) m_tool->on_pointer_up(m_context, event.position);
            m_tool = nullptr;
            break;
        }
        case Event::Kind::Cancel:
            if (m_tool) (void)m_tool->on_cancel(m_context);
            m_tool = nullptr;
            break;
    }
}

}  // namespace lsp
