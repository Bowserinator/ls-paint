#pragma once

#include "core/canvas_document.hpp"
#include "core/pixel_source.hpp"

namespace lsp {

// The picture of a document as it is shown.
class DocumentSource final : public PixelSource {
public:
    explicit DocumentSource(const CanvasDocument& document) : m_document(document) {}

    [[nodiscard]] RectI bounds() const override { return m_document.bounds(); }
    [[nodiscard]] PixelBuffer read(RectI region) const override { return m_document.display_region(region); }
    [[nodiscard]] PixelBuffer read_reduced(RectI area, int factor) const override {
        return m_document.display_reduced(area, factor);
    }

private:
    const CanvasDocument& m_document;
};

}  // namespace lsp
