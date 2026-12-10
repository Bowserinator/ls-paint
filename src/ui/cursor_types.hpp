#pragma once

#include <optional>

#include "appwindow.h"
#include "drawing/tools/selection_handles.hpp"

namespace lsp {

enum class ResizeCursor { None, Horizontal, Vertical, DiagonalNwSe, DiagonalNeSw };

[[nodiscard]] inline ResizeCursor resize_cursor_for(std::optional<SelectionHandle> handle) noexcept {
    if (!handle) return ResizeCursor::None;
    switch (*handle) {
        case SelectionHandle::E:
        case SelectionHandle::W: return ResizeCursor::Horizontal;
        case SelectionHandle::N:
        case SelectionHandle::S: return ResizeCursor::Vertical;
        case SelectionHandle::Nw:
        case SelectionHandle::Se: return ResizeCursor::DiagonalNwSe;
        case SelectionHandle::Ne:
        case SelectionHandle::Sw: return ResizeCursor::DiagonalNeSw;
    }
    return ResizeCursor::None;
}

[[nodiscard]] inline EResizeCursor resize_cursor_to_slint(ResizeCursor cursor) noexcept {
    switch (cursor) {
        case ResizeCursor::Horizontal: return EResizeCursor::HORIZONTAL;
        case ResizeCursor::Vertical: return EResizeCursor::VERTICAL;
        case ResizeCursor::DiagonalNwSe: return EResizeCursor::NWSE;
        case ResizeCursor::DiagonalNeSw: return EResizeCursor::NESW;
        case ResizeCursor::None: break;
    }
    return EResizeCursor::NONE;
}

}  // namespace lsp
