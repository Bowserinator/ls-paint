#pragma once

#include <cstddef>
#include <utility>

#include "core/pixel_delta.hpp"
#include "drawing/history/command.hpp"

namespace lsp {

class PaintStrokeCommand final : public ICommand {
public:
    explicit PaintStrokeCommand(PixelDelta delta) : m_delta(std::move(delta)) {}

    void undo(CanvasDocument& document) override;
    void redo(CanvasDocument& document) override;

    [[nodiscard]] std::size_t memory_bytes() const noexcept override { return m_delta.memory_bytes(); }

private:
    PixelDelta m_delta;
};

}  // namespace lsp
