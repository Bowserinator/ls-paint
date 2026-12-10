#include "drawing/history/commands/paint_stroke_command.hpp"

#include "core/canvas_document.hpp"

namespace lsp {

void PaintStrokeCommand::undo(CanvasDocument& document) {
    document.undo_delta(m_delta);
}

void PaintStrokeCommand::redo(CanvasDocument& document) {
    document.redo_delta(m_delta);
}

}  // namespace lsp
