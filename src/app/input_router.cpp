#include "app/input_router.hpp"

#include <utility>

#include "drawing/tools/tool_context.hpp"

namespace lsp {

void InputRouter::pointer_down(ToolId tool, Point2f position, PointerButton button) {
    if (m_active) {
        // A gesture owns the pointer until it ends. The other button asks for
        // it back: the gesture is abandoned rather than left to swallow the
        // press, which is what Escape does too.
        if (button == PointerButton::Secondary) {
            (void)cancel(tool);
            return;
        }
        // The same button cannot be pressed twice: its release was lost, so the
        // old gesture is dropped and this press starts a new one.
        if (button != m_press_button) return;
        pointer_cancel();
    }
    ITool* instance = m_registry.find(tool);
    const std::optional<ToolDescriptor> descriptor = m_registry.describe(tool);
    if (instance != nullptr && descriptor && descriptor->runs_off_ui_thread) {
        m_active = instance;
        m_threaded = true;
        m_press_button = button;
        m_worker.begin(*instance, position, button, m_context.brush, m_context.colors);
        return;
    }
    const std::lock_guard document(m_document_mutex);
    if (!descriptor || descriptor->commits_selection_on_down) m_context.commit_selection();
    m_active = instance;
    if (m_active) {
        m_press_button = button;
        m_active->on_pointer_down(m_context, position, button);
    }
}

void InputRouter::pointer_move(ToolId tool, Point2f position, bool shift) {
    m_context.shift = shift;
    if (m_threaded) {
        m_worker.move(position);
        return;
    }
    ITool* instance = m_active != nullptr ? m_active : m_registry.find(tool);
    const std::optional<ToolDescriptor> descriptor = m_registry.describe(tool);
    // A freehand tool has nothing to follow between gestures.
    if (instance && (!descriptor || !descriptor->runs_off_ui_thread)) {
        const std::lock_guard document(m_document_mutex);
        instance->on_pointer_move(m_context, position);
    }
}

void InputRouter::pointer_up(Point2f position, PointerButton button) {
    if (!m_active || button != m_press_button) return;
    if (m_threaded) {
        m_worker.end(position);
        m_threaded = false;
    } else {
        const std::lock_guard document(m_document_mutex);
        m_active->on_pointer_up(m_context, position);
    }
    m_active = nullptr;
}

void InputRouter::pointer_cancel() {
    // The pointer came back before the gesture could end, so there is no
    // release to look forward to: abandon what it has done instead.
    if (m_active) {
        if (m_threaded) {
            m_worker.cancel();
            m_threaded = false;
        } else {
            const std::lock_guard document(m_document_mutex);
            (void)m_active->on_cancel(m_context);
        }
        m_active = nullptr;
    }
}

void InputRouter::key(ToolId tool, std::string_view text) {
    // Mid-gesture keys belong to the gesture, not to the tool's idle handling.
    if (m_active) return;
    const std::lock_guard document(m_document_mutex);
    if (ITool* instance = m_registry.find(tool)) instance->on_key_pressed(m_context, text);
}

bool InputRouter::cancel(ToolId tool) {
    if (m_active) {
        if (m_threaded) {
            m_worker.cancel();
            m_threaded = false;
        } else {
            const std::lock_guard document(m_document_mutex);
            const bool abandoned = m_active->on_cancel(m_context);
            m_active = nullptr;
            return abandoned;
        }
        m_active = nullptr;
        return true;
    }
    // Nothing in flight: the selected tool may still have something to abandon,
    // such as a block hovering over the canvas.
    const std::lock_guard document(m_document_mutex);
    ITool* instance = m_registry.find(tool);
    return instance != nullptr && instance->on_cancel(m_context);
}

void InputRouter::double_click(ToolId tool) {
    const std::lock_guard document(m_document_mutex);
    if (ITool* instance = m_registry.find(tool)) instance->on_double_click(m_context);
}

void InputRouter::deactivate(ToolId tool) {
    // A tool switch ends any gesture that tool still owns; the tool itself does
    // the abandoning, so the router only has to forget it.
    if (m_active == m_registry.find(tool)) {
        if (m_threaded) {
            m_worker.cancel();
            m_threaded = false;
        }
        m_active = nullptr;
    }
    const std::lock_guard document(m_document_mutex);
    if (ITool* instance = m_registry.find(tool)) instance->on_deactivate(m_context);
}

void InputRouter::frame(ToolId tool) {
    if (ITool* instance = m_registry.find(tool)) instance->on_frame(m_context);
}

void InputRouter::options_changed(ToolId tool) {
    if (ITool* instance = m_registry.find(tool)) instance->on_options_changed(m_context);
}

}  // namespace lsp
