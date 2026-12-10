#pragma once

#include <functional>
#include <mutex>
#include <string_view>

#include "app/stroke_worker.hpp"
#include "drawing/tools/tool.hpp"
#include "drawing/tools/tool_registry.hpp"

namespace lsp {

class InputRouter {
public:
    InputRouter(const ToolRegistry& registry, ToolContext& context, std::recursive_mutex& document_mutex)
        : m_registry(registry), m_context(context), m_document_mutex(document_mutex),
          m_worker(context, document_mutex) {}

    void pointer_down(ToolId tool, Point2f position, PointerButton button);
    // The hover position still reaches the tool between clicks: a shape preview
    // and an open polygon both follow the cursor. `shift` is the modifier state
    // of that event.
    void pointer_move(ToolId tool, Point2f position, bool shift);
    void pointer_up(Point2f position, PointerButton button);
    // The toolkit took the pointer away mid-gesture: abandon it, never finish
    // it, because the release that would have ended it is not coming.
    void pointer_cancel();
    void key(ToolId tool, std::string_view text);
    // Abandons the gesture in flight, or whatever the selected tool has left
    // hanging when none is. Returns whether anything was abandoned.
    bool cancel(ToolId tool);
    void double_click(ToolId tool);
    void deactivate(ToolId tool);
    void frame(ToolId tool);
    void options_changed(ToolId tool);

    // Called on another thread whenever a freehand gesture has painted more.
    void set_progress_listener(std::function<void()> listener) {
        m_worker.set_progress_listener(std::move(listener));
    }

    // True while a gesture is in flight. Shortcuts must not fire mid-stroke:
    // undoing the stroke that is still being recorded corrupts it. A freehand
    // gesture is only over for the document once its release has returned.
    [[nodiscard]] bool active() const noexcept { return m_active != nullptr; }
    // See StrokeWorker::window_waiting().
    [[nodiscard]] std::atomic<bool>& window_waiting() noexcept { return m_worker.window_waiting(); }

private:
    // The tools live as long as the registry, which outlives the router and so
    // the worker's thread.
    const ToolRegistry& m_registry;
    ToolContext& m_context;
    // Held while a tool edits the document on the calling thread, so it cannot
    // overlap the worker. Never held while waiting for the worker.
    std::recursive_mutex& m_document_mutex;
    ITool* m_active = nullptr;
    // Whether the gesture in flight is being applied by the worker.
    bool m_threaded = false;
    StrokeWorker m_worker;
    // The button that started the gesture. Only its release ends it, so a
    // stray click of the other button cannot cut a stroke short.
    PointerButton m_press_button = PointerButton::Primary;
};

}  // namespace lsp
