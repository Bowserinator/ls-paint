#include "drawing/tools/stroke_recorder.hpp"

#include <cstdio>
#include <memory>
#include <utility>
#include <vector>

#include "drawing/history/commands/paint_stroke_command.hpp"
#include "util/diag/telemetry.hpp"
#include "util/diag/log.hpp"

namespace lsp {

StrokeRecorder::StrokeRecorder(CanvasDocument& document) : m_document(document) {
    m_document.recording().begin_recording();
}

StrokeRecorder::~StrokeRecorder() {
    if (m_recording) (void)m_document.recording().end_recording();
}

void StrokeRecorder::commit(HistoryStack& history) {
    if (!m_recording) return;
    m_recording = false;
    const Scoped timed(m_document.telemetry(), Step::Commit);
    std::vector<TileImage> recorded;
    {
        const Scoped before_timer(m_document.telemetry(), Step::UndoBefore);
        recorded = m_document.recording().end_recording();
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
        const Scoped after_timer(m_document.telemetry(), Step::UndoAfter);
        after = m_document.pixels().read_regions(areas);
    }
    PixelDelta delta;
    {
        const Scoped compare_timer(m_document.telemetry(), Step::UndoCompare);
        delta = PixelDelta::from_tiles(areas, std::move(before), std::move(after));
    }
    if (m_document.telemetry().enabled())
        LSP_LOG_DEBUG("undo commit of %zu squares, %.1f MB kept", areas.size(),
                     static_cast<double>(delta.memory_bytes()) / (1024.0 * 1024.0));
    // A change that never reached a pixel, such as one clipped away by the
    // selection, must not take up an undo step.
    if (delta.empty()) return;
    history.push(std::make_unique<PaintStrokeCommand>(std::move(delta)));
}

}  // namespace lsp
