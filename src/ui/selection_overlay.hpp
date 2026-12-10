#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

#include <slint.h>

#include "app/app_controller.hpp"
#include "appwindow.h"
#include "core/pixel_buffer.hpp"
#include "render/canvas_presenter.hpp"
#include "drawing/tools/shape_tool.hpp"
#include "util/diag/debug_stats.hpp"
#include "util/types.hpp"

namespace lsp {

// Synchronizes selection marching ants, grip handles, shape preview patches,
// hover color readout, and cursor overlay graphics with the main window.
class SelectionOverlayController {
public:
    SelectionOverlayController(AppWindow& window, AppController& controller, CanvasPresenter& canvas,
                               Diagnostics diagnostics, std::function<bool()> is_live_stroke);

    void update_shape_overlay();
    void update_hover();
    void update_ants();

private:
    static constexpr int kAntPhasePeriod = 6;

    void sync_ants_timer(bool needed);
    void advance_ant_phase();
    void publish_hover_color();
    void publish_cursor_overlay();
    void publish_grips(std::vector<SelectionGrip> grips);
    void publish_ant_edges(const RectI& box, const std::optional<RectI>& clip);
    void publish_ant_edges_phase();
    void publish_ant_dashes_phase();
    void clear_ant_edges();
    void clear_ant_dashes();

    struct AntEdge {
        int x = 0;
        int y = 0;
        int length = 0;
        bool horizontal = true;
        int first_step = 0;
        int sign = 1;
        std::array<std::optional<slint::Image>, kAntPhasePeriod> frames;
    };

    struct AntOutline {
        std::vector<Point2f> points;
        bool closed = false;
    };

    struct AntDashFrame {
        std::shared_ptr<slint::VectorModel<SelectionDash>> dark;
        std::shared_ptr<slint::VectorModel<SelectionDash>> light;
    };

    struct AntsInputKey {
        bool valid = false;
        bool visible = false;
        bool drawing = false;
        bool shape_gripped = false;
        bool text_gripped = false;
        bool dragging = false;
        std::uint64_t selection_revision = 0;
        RectI bounds;
        bool has_floating = false;
        float floating_rotation = 0.0f;
        RectI turn_bounds;
        bool lassoing = false;
        std::size_t lasso_count = 0;
        float lasso_last_x = 0.0f;
        float lasso_last_y = 0.0f;
        ETool tool = ETool::PENCIL;
        RectI text_box;
        std::uint64_t shape_revision = 0;
        bool shape_framed = false;
        RectI shape_frame;
        float shape_rotation = 0.0f;
        std::size_t shape_points = 0;
        float scale = 0.0f;
        float view_x = 0.0f;
        float view_y = 0.0f;
        float view_w = 0.0f;
        float view_h = 0.0f;

        friend bool operator==(const AntsInputKey&, const AntsInputKey&) = default;
    };

    AppWindow& m_window;
    AppController& m_controller;
    CanvasPresenter& m_canvas;
    Diagnostics m_diagnostics;
    std::function<bool()> m_is_live_stroke;

    slint::Timer m_ants_timer;
    PixelBuffer m_overlay_pixels;
    int m_overlay_reach = 0;
    std::uint64_t m_hover_serial = 0;
    int m_hover_x = 0;
    int m_hover_y = 0;
    bool m_hover_valid = false;
    int m_ant_phase = 0;
    std::vector<float> m_ants_key;
    std::vector<AntOutline> m_ant_outlines;
    std::optional<RectI> m_ant_clip;
    std::array<AntDashFrame, kAntPhasePeriod> m_ant_dash_frames;
    int m_ant_dashes_phase = -1;
    bool m_ants_visible = false;
    bool m_ants_edges_shown = false;
    bool m_ants_dashes_shown = false;
    bool m_ants_clip_eligible = false;
    AntsInputKey m_ants_input;
    std::vector<AntEdge> m_ant_edges;
    std::vector<int> m_ant_edges_key;
    int m_ant_edges_phase = -1;
    std::shared_ptr<slint::VectorModel<SelectionEdge>> m_ant_edge_model;
    bool m_rotate_hover = false;
    bool m_rotate_active = false;
    bool m_move_hover = false;
    bool m_move_active = false;
    std::vector<float> m_text_grips_key;
    std::shared_ptr<slint::VectorModel<SelectionGrip>> m_grips;
    std::shared_ptr<slint::VectorModel<StrokePatch>> m_shape_patches;
    std::uint64_t m_shape_preview_revision = 0;
    bool m_shape_art_shown = false;
};

}  // namespace lsp
