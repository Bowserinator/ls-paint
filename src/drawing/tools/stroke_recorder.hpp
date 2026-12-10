#pragma once

#include "core/canvas_document.hpp"
#include "drawing/history/history_stack.hpp"

namespace lsp {

// Collects what a change to the canvas alters, from construction until commit(),
// and records it as one history entry.
class StrokeRecorder {
public:
    explicit StrokeRecorder(CanvasDocument& document);
    ~StrokeRecorder();
    StrokeRecorder(const StrokeRecorder&) = delete;
    StrokeRecorder& operator=(const StrokeRecorder&) = delete;

    void commit(HistoryStack& history);

private:
    CanvasDocument& m_document;
    bool m_recording = true;
};

}  // namespace lsp
