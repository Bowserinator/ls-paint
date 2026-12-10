#include "render/canvas_presenter.hpp"

#include <algorithm>
#include <optional>
#include <utility>

#include "core/document_source.hpp"
#include "render/tuning.hpp"
#include "util/math.hpp"

namespace lsp {

namespace {

constexpr auto kStrokeIdle = std::chrono::milliseconds(150);
constexpr auto kStrokeFlush = std::chrono::milliseconds(30);
constexpr auto kStrokeFlushSlow = std::chrono::milliseconds(8);
constexpr auto kStrokeFlushLongest = std::chrono::milliseconds(100);

}  // namespace

CanvasPresenter::CanvasPresenter(AppWindow& window, DirectCanvasHost& host, CanvasDocument& document,
                                 Diagnostics diagnostics, std::string preparing_message, std::string failed_message,
                                 std::function<bool()> is_live_stroke, std::function<void()> on_direct_entered,
                                 std::function<void(std::string)> on_direct_failed)
    : m_window(window),
      m_document(document),
      m_diagnostics(diagnostics),
      m_preparing_message(std::move(preparing_message)),
      m_failed_message(std::move(failed_message)),
      m_is_live_stroke(std::move(is_live_stroke)),
      m_on_direct_entered(std::move(on_direct_entered)),
      m_stroke_flush_interval(kStrokeFlush) {
    m_bridge.set_diagnostics(m_diagnostics);
    m_canvas_tiles = std::make_shared<slint::VectorModel<CanvasTile>>();
    m_window.set_canvas_tiles(m_canvas_tiles);
    m_stroke_patches = std::make_shared<slint::VectorModel<StrokePatch>>();
    m_window.set_stroke_patches(m_stroke_patches);
    m_bridge.attach([this] { wake_canvas(); }, [this] { publish_canvas(); });
    m_direct = std::make_unique<DirectCanvas>(
        m_window, host, [this] { enter_direct(); }, std::move(on_direct_failed));
}

CanvasPresenter::~CanvasPresenter() { shutdown(); }

void CanvasPresenter::shutdown() { m_bridge.shutdown(); }

void CanvasPresenter::set_view(const ViewArea& area, float zoom) {
    apply_zoom(zoom);
    const int left = floor_to_int(area.x) - 1;
    const int top = floor_to_int(area.y) - 1;
    if (direct()) return;
    m_bridge.set_view(DocumentSource(m_document),
                      RectI{left, top, ceil_to_int(area.width) + 2, ceil_to_int(area.height) + 2});
}

void CanvasPresenter::apply_zoom(float zoom) {
    const float scale = m_window.window().scale_factor();
    const float ratio = scale > 0.0f ? scale : 1.0f;
    if (zoom == m_bridge.zoom() && ratio == m_bridge.device_ratio()) return;
    m_bridge.set_zoom(zoom, ratio);
    m_window.set_device_ratio(ratio);
    if (m_direct) {
        constexpr int kMaxLevel = 6;
        int level = 0;
        while (level < kMaxLevel && zoom * ratio * static_cast<float>(1 << (level + 1)) <= 1.0f) ++level;
        m_direct->set_level(level);
    }
    if (!direct()) m_bridge.poll(DocumentSource(m_document));
}

void CanvasPresenter::enter_direct() {
    m_canvas_tiles->clear();
    m_canvas_shown.clear();
    m_stroke_patches->clear();
    m_stroke_edits.clear();
    m_stroke_pixels = 0;
    m_window.set_canvas_ready(true);
    ++m_paper_serial;
    m_direct->request_frame();
    if (m_on_direct_entered) m_on_direct_entered();
}

void CanvasPresenter::request_art() {
    if (m_direct) m_direct->request_art();
}

void CanvasPresenter::update() {
    std::vector<RectI> dirty;
    if (m_document.floating().has_value()) m_document.mark_dirty(m_document.bounds());
    {
        const ScopedPhase flushing(m_diagnostics, Phase::Flush);
        dirty = m_document.flush_regions();
    }
    if (!dirty.empty()) ++m_paper_serial;
    if (direct()) {
        if (!dirty.empty()) m_direct->request_frame();
        return;
    }
    const bool live = m_is_live_stroke && m_is_live_stroke();
    if (!dirty.empty() && live) {
        for (const RectI& region : dirty) show_stroke_edit(DocumentSource(m_document), region);
        dirty.clear();
    }
    const bool full = m_stroke_patches->row_count() >= kStrokeOverlayMaxPictures ||
                      m_stroke_pixels >= kStrokeOverlayMaxPixels;
    if (live && !full) return;
    if (!dirty.empty()) m_stroke_edits.insert(m_stroke_edits.end(), dirty.begin(), dirty.end());
    if (!m_stroke_edits.empty()) {
        settle_stroke(full);
        return;
    }
    m_bridge.poll(DocumentSource(m_document));
    release_stroke_patches(full);
}

void CanvasPresenter::wake_canvas() {
    if (direct()) {
        update();
        return;
    }
    if (!(m_is_live_stroke && m_is_live_stroke())) {
        update();
        return;
    }
    m_bridge.poll(DocumentSource(m_document));
    release_stroke_patches();
}

void CanvasPresenter::show_stroke_edit(const PixelSource& paper, RectI region) {
    region = region.intersected(paper.bounds());
    if (region.empty()) return;
    m_stroke_patches->push_back(
        StrokePatch{image_from(paper.read(region), m_diagnostics), static_cast<float>(region.x),
                    static_cast<float>(region.y)});
    m_stroke_edits.push_back(region);
    m_stroke_pixels += static_cast<std::size_t>(region.width) * static_cast<std::size_t>(region.height);
    m_stroke_idle_timer.start(slint::TimerMode::SingleShot, kStrokeIdle, [this] { settle_stroke(); });
    if (!m_stroke_flush_timer.running())
        m_stroke_flush_timer.start(slint::TimerMode::SingleShot, m_stroke_flush_interval, [this] { flush_stroke(); });
}

void CanvasPresenter::flush_stroke() {
    const auto began = std::chrono::steady_clock::now();
    settle_stroke();
    const auto spent = std::chrono::steady_clock::now() - began;
    m_stroke_flush_interval = spent > kStrokeFlushSlow ? std::min(m_stroke_flush_interval * 2, kStrokeFlushLongest)
                                                       : std::max(m_stroke_flush_interval / 2, kStrokeFlush);
}

void CanvasPresenter::settle_stroke(bool force) {
    if (direct()) return;
    m_stroke_idle_timer.stop();
    m_stroke_flush_timer.stop();
    const bool live = m_is_live_stroke && m_is_live_stroke();
    if (!live) m_stroke_flush_interval = kStrokeFlush;
    if (m_stroke_edits.empty()) {
        release_stroke_patches(force);
        return;
    }
    const std::vector<RectI> edits = std::move(m_stroke_edits);
    m_stroke_edits.clear();
    if (live) m_bridge.mark_moving();
    m_bridge.upload(DocumentSource(m_document), edits, m_document.generation());
    release_stroke_patches(force);
}

void CanvasPresenter::release_stroke_patches(bool force) {
    if (m_stroke_patches->row_count() == 0) return;
    if (!force && !m_bridge.idle()) return;
    m_stroke_patches->clear();
    m_stroke_pixels = 0;
}

void CanvasPresenter::publish_canvas() {
    const ScopedPhase timing(m_diagnostics, Phase::Rows);
    const CanvasPresentation& picture = m_bridge.presentation();
    const auto row_of = [](const TilePlacement& tile) {
        CanvasTile row;
        row.source = tile.image;
        row.x = static_cast<float>(tile.area.x);
        row.y = static_cast<float>(tile.area.y);
        row.width = static_cast<float>(tile.area.width);
        row.height = static_cast<float>(tile.area.height);
        row.clip_x = tile.clip.x;
        row.clip_y = tile.clip.y;
        row.clip_width = tile.clip.width;
        row.clip_height = tile.clip.height;
        row.bleed_x = tile.bleed_x;
        row.bleed_y = tile.bleed_y;
        row.pixelated = tile.pixelated;
        return row;
    };
    for (std::size_t i = 0; i < picture.tiles.size(); ++i) {
        if (i < m_canvas_shown.size() && same_picture(picture.tiles[i], m_canvas_shown[i])) continue;
        m_diagnostics.bump(Counters::TileRow);
        if (i < m_canvas_tiles->row_count())
            m_canvas_tiles->set_row_data(i, row_of(picture.tiles[i]));
        else
            m_canvas_tiles->push_back(row_of(picture.tiles[i]));
    }
    while (m_canvas_tiles->row_count() > picture.tiles.size()) m_canvas_tiles->erase(m_canvas_tiles->row_count() - 1);
    m_canvas_shown = picture.tiles;
    m_window.set_canvas_ready(picture.ready);
    m_window.set_canvas_message(
        slint::SharedString(picture.failed ? m_failed_message : m_preparing_message));
}

}  // namespace lsp
