#include "tools/stroke_recorder.hpp"

#include <cstdio>
#include <memory>
#include <utility>
#include <vector>

#include "history/commands/paint_stroke_command.hpp"
#include "utils/timing.hpp"

namespace lsp {

StrokeRecorder::StrokeRecorder(CanvasDocument& document) : m_document(document) {
    m_document.backend().begin_recording();
}

StrokeRecorder::~StrokeRecorder() {
    if (m_recording) (void)m_document.backend().end_recording();
}

void StrokeRecorder::commit(HistoryStack& history) {
    if (!m_recording) return;
    m_recording = false;
    const timing::Scoped timed(timing::Commit);
    ICanvasBackend& canvas = m_document.backend();
    std::vector<TileImage> recorded;
    {
        const timing::Scoped before_timer(timing::UndoBefore);
        recorded = canvas.end_recording();
    }
    std::vector<RectI> areas;
    std::vector<PixelBuffer> before;
    areas.reserve(recorded.size());
    before.reserve(recorded.size());
    for (TileImage& tile : recorded) {
        areas.push_back(tile.area);
        before.push_back(std::move(tile.pixels));
    }
    std::vector<PixelBuffer> after;
    {
        const timing::Scoped after_timer(timing::UndoAfter);
        after = canvas.read_regions(areas);
    }
    PixelDelta delta;
    {
        const timing::Scoped compare_timer(timing::UndoCompare);
        delta = PixelDelta::from_tiles(areas, std::move(before), std::move(after));
    }
    if (timing::enabled)
        std::fprintf(stderr, "ls_paint: undo commit of %zu squares, %.1f MB kept\n", areas.size(),
                     static_cast<double>(delta.memory_bytes()) / (1024.0 * 1024.0));
    // A change that never reached a pixel, such as one clipped away by the
    // selection, must not take up an undo step.
    if (delta.empty()) return;
    history.push(std::make_unique<PaintStrokeCommand>(std::move(delta)));
}

}  // namespace lsp
