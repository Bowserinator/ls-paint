#pragma once

#include <cstddef>
#include <optional>
#include <utility>

#include "core/canvas_document.hpp"
#include "drawing/history/command.hpp"

namespace lsp {

// Undo entry for a whole-image geometry change (resize, crop, rotate, flip, or
// a paste that grew the canvas). Undo and redo swap the document's state with
// the one kept here.
class CanvasResizeCommand final : public ICommand {
public:
    CanvasResizeCommand(PixelBuffer before, SelectionMask selection_before,
                        std::optional<FloatingContents> floating_before)
        : m_before(std::move(before)),
          m_selection(std::move(selection_before)),
          m_floating(std::move(floating_before)) {}

    void undo(CanvasDocument& document) override { exchange(document); }
    void redo(CanvasDocument& document) override { exchange(document); }

    [[nodiscard]] std::size_t memory_bytes() const noexcept override {
        std::size_t total = m_before.storage_bytes();
        total += m_selection.memory_bytes();
        if (m_floating) total += m_floating->memory_bytes();
        return total;
    }

private:
    void exchange(CanvasDocument& document) {
        // The selection and the contents belong to the pixels they came with.
        if (!document.swap_pixels(m_before)) return;
        std::swap(m_selection, document.selection());
        std::swap(m_floating, document.floating());
    }

    PixelBuffer m_before;
    SelectionMask m_selection;
    std::optional<FloatingContents> m_floating;
};

}  // namespace lsp
