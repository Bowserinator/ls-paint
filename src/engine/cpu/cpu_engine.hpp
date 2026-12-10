#pragma once

#include <optional>
#include <span>
#include <vector>

#include "engine/cpu/brush_engine.hpp"
#include "core/dirty_regions.hpp"
#include "core/document/engine_port.hpp"
#include "util/geometry.hpp"

namespace lsp {

// Paints on the processor and keeps the canvas in main memory.
class CpuEngine final : public ICanvasEngine {
public:
    static constexpr int kInputCoalesceMs = 16;

    CpuEngine(int width, int height, Rgba8 fill);

    void begin_stroke(const BrushParams& params) override;
    RectI stroke_to(Point2f point) override;
    RectI end_stroke() override;
    void cancel_stroke() override;

    RectI stamp(const Dab& dab) override;
    RectI fill(Point2i seed, Rgba8 color, const SelectionMask* clip) override;
    RectI clear(RectI region, Rgba8 color) override;

    [[nodiscard]] PixelBuffer read_region(RectI region) const override;
    [[nodiscard]] std::vector<PixelBuffer> read_regions(std::span<const RectI> regions) const override;
    void write_region(RectI region, const PixelBuffer& source) override;

    void begin_recording() override;
    [[nodiscard]] std::vector<TileImage> end_recording() override;

    void resize(int width, int height, Rgba8 fill) override;
    [[nodiscard]] int width() const override { return m_pixels.width(); }
    [[nodiscard]] int height() const override { return m_pixels.height(); }

    void set_floating(const FloatingContents* contents, std::optional<Rgba8> transparent) override;
    [[nodiscard]] PixelBuffer read_display(RectI region) const override;

    [[nodiscard]] PixelBuffer read_reduced(RectI, int) const override { return {}; }

    [[nodiscard]] EngineInfo info() const override { return {"cpu", kInputCoalesceMs, false}; }

    void present() override {}

    [[nodiscard]] std::optional<RectI> take_dirty_region() override;
    [[nodiscard]] std::vector<RectI> take_dirty_regions() override;

private:
    void mark_dirty(RectI region);
    [[nodiscard]] const SelectionMask& clip_or_open(const SelectionMask* clip) const noexcept {
        return clip != nullptr ? *clip : m_open;
    }

    PixelBuffer m_pixels;
    DirtyRegions m_dirty;

    // The canvas as it was when recording began, and the squares changed since.
    bool m_recording = false;
    PixelBuffer m_recording_base;
    TileSet m_changed_tiles;
    // A selection that holds nothing back.
    SelectionMask m_open;

    std::optional<FloatingContents> m_floating;
    std::optional<Rgba8> m_transparent;

    std::optional<BrushEngine> m_engine;
    // The canvas as the stroke found it.
    PixelBuffer m_stroke_source;
    RectI m_stroke_area;
};

}  // namespace lsp
