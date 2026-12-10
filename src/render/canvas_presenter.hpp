#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include <slint.h>

#include "appwindow.h"
#include "core/canvas_document.hpp"
#include "render/direct_canvas.hpp"
#include "render/slint_bridge.hpp"
#include "util/diag/debug_stats.hpp"

namespace lsp {

// Coordinates canvas tile caching, live stroke overlay patches, and direct GPU presentation.
class CanvasPresenter {
public:
    CanvasPresenter(AppWindow& window, DirectCanvasHost& host, CanvasDocument& document, Diagnostics diagnostics,
                    std::string preparing_message, std::string failed_message,
                    std::function<bool()> is_live_stroke, std::function<void()> on_direct_entered,
                    std::function<void(std::string)> on_direct_failed);
    ~CanvasPresenter();

    CanvasPresenter(const CanvasPresenter&) = delete;
    CanvasPresenter& operator=(const CanvasPresenter&) = delete;

    void shutdown();
    void set_view(const ViewArea& area, float zoom);
    void apply_zoom(float zoom);
    void update();
    void settle_stroke(bool force = false);
    void request_art();

    [[nodiscard]] bool direct() const noexcept { return m_direct && m_direct->active(); }
    [[nodiscard]] float zoom() const { return m_bridge.zoom(); }
    [[nodiscard]] float device_ratio() const { return m_bridge.device_ratio(); }
    [[nodiscard]] std::uint64_t paper_serial() const noexcept { return m_paper_serial; }
    [[nodiscard]] std::size_t shown_tile_count() const noexcept { return m_canvas_shown.size(); }
    [[nodiscard]] std::size_t cache_bytes() const { return m_bridge.cache_bytes(); }

private:
    void enter_direct();
    void wake_canvas();
    void publish_canvas();
    void show_stroke_edit(const PixelSource& paper, RectI region);
    void flush_stroke();
    void release_stroke_patches(bool force = false);

    AppWindow& m_window;
    CanvasDocument& m_document;
    Diagnostics m_diagnostics;
    std::string m_preparing_message;
    std::string m_failed_message;
    std::function<bool()> m_is_live_stroke;
    std::function<void()> m_on_direct_entered;
    SlintBridge m_bridge;
    std::unique_ptr<DirectCanvas> m_direct;
    std::shared_ptr<slint::VectorModel<CanvasTile>> m_canvas_tiles;
    std::vector<TilePlacement> m_canvas_shown;
    std::shared_ptr<slint::VectorModel<StrokePatch>> m_stroke_patches;
    std::vector<RectI> m_stroke_edits;
    std::size_t m_stroke_pixels = 0;
    slint::Timer m_stroke_idle_timer;
    slint::Timer m_stroke_flush_timer;
    std::chrono::milliseconds m_stroke_flush_interval{};
    std::uint64_t m_paper_serial = 0;
};

}  // namespace lsp
