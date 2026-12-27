#pragma once

#include <array>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

#include "drawing/brushes/brush_planner.hpp"
#include "core/dirty_regions.hpp"
#include "core/document/engine_port.hpp"
#include "engine/gl/gl_context.hpp"
#include "engine/gl/gl_program.hpp"
#include "engine/gl/gl_texture.hpp"
#include "util/geometry.hpp"

namespace lsp {

class CpuEngine;

// Paints on the graphics card and keeps the canvas there. Strokes, stamps,
// floods and clears are all worked out by the card, with the outcome of the
// CPU backend: exactly for hard tips and flat fills, and to within a rounding
// step of one colour level for the soft and textured kinds, whose ink is a
// formula in floating point.
class GlEngine final : public ICanvasEngine, public TextureExport {
public:
    static constexpr int kInputCoalesceMs = 5;

    // Returns null and sets `error` when the canvas cannot be made on the card.
    [[nodiscard]] static std::unique_ptr<GlEngine> create(int width, int height, Rgba8 fill,
                                                                 std::string* error = nullptr);
    // The same, drawing on `context`.
    [[nodiscard]] static std::unique_ptr<GlEngine> create(int width, int height, Rgba8 fill,
                                                                 std::shared_ptr<gl::GlContext> context,
                                                                 std::string* error = nullptr);
    ~GlEngine() override;

    void begin_stroke(const BrushParams& params) override;
    RectI stroke_to(Point2f point) override;
    RectI stroke_path(std::span<const Point2f> points) override;
    RectI end_stroke() override;
    void cancel_stroke() override;

    RectI stamp(const Dab& dab) override;
    RectI fill(Point2i seed, Rgba8 color, const SelectionMask* clip) override;
    RectI clear(RectI region, Rgba8 color) override;

    [[nodiscard]] PixelBuffer read_region(RectI region) const override;
    [[nodiscard]] std::vector<PixelBuffer> read_regions(std::span<const RectI> regions) const override;
    void write_region(RectI region, const PixelBuffer& source) override;
    void write_regions(std::span<const RectI> regions, std::span<const PixelBuffer> sources) override;

    void begin_recording() override;
    [[nodiscard]] std::vector<TileImage> end_recording() override;

    void resize(int width, int height, Rgba8 fill) override;
    [[nodiscard]] int width() const override { return m_canvas->width(); }
    [[nodiscard]] int height() const override { return m_canvas->height(); }

    void set_floating(const FloatingContents* contents, std::optional<Rgba8> transparent) override;
    [[nodiscard]] bool preview_resize(SelectionMask& selection, FloatingContents& floating, RectI bounds) override;
    [[nodiscard]] bool preview_turn(SelectionMask& selection, FloatingContents& floating, float degrees) override;
    [[nodiscard]] PixelBuffer read_display(RectI region) const override;

    [[nodiscard]] PixelBuffer read_reduced(RectI area, int factor) const override;

    void use_telemetry(Telemetry& telemetry) override { m_telemetry = &telemetry; }
    [[nodiscard]] EngineInfo info() const override { return {"gl", kInputCoalesceMs, true}; }

    [[nodiscard]] std::optional<RectI> paint_art(const ShapeArt& art, const SelectionMask* clip) override;
    [[nodiscard]] bool show_art(const ShapeArt& art, RectI area, const SelectionMask* clip) override;
    void hide_art() override;

    void present() override;
    [[nodiscard]] TextureExport* texture_export() override { return this; }
    [[nodiscard]] TextureHandle texture(int level) override;
    [[nodiscard]] TextureHandle art_texture() override;
    [[nodiscard]] TextureHandle texture_async(int level) override;
    [[nodiscard]] TextureHandle art_texture_async() override;
    void wait_texture_sync(const TextureHandle& handle) override;
    void release_retired_textures() override;
    void set_translucent(bool translucent) override;

    [[nodiscard]] bool crop_to(RectI region) override;
    [[nodiscard]] bool scale_to(int width, int height) override;
    [[nodiscard]] bool transform_canvas(CanvasTransform transform) override;

    [[nodiscard]] std::optional<RectI> take_dirty_region() override;
    [[nodiscard]] std::vector<RectI> take_dirty_regions() override;

private:
    class SourceView;
    class Pass;
    struct Programs;

    explicit GlEngine(std::shared_ptr<gl::GlContext> context);

    [[nodiscard]] RectI bounds() const noexcept { return {0, 0, width(), height()}; }
    void mark_dirty(RectI region);
    void reset_after_geometry();
    // Starts keeping the squares of `area` that recording has not kept yet. To
    // be called before the area changes.
    void record(RectI area);
    void record_regions(std::span<const RectI> areas);
    // Makes `texture` a picture as large as the canvas when it is not one yet.
    [[nodiscard]] bool ensure_layer(std::unique_ptr<gl::GlTexture>& texture,
                                    std::optional<Rgba8> fill = std::nullopt) const;
    [[nodiscard]] bool load_clip(const SelectionMask* clip);
    // Drops what only a stroke needs.
    void reset_stroke_resources();

    // Keeps the canvas as it was before the stroke wherever the stroke reaches.
    void capture(RectI area);
    // Gives the stamp program what holds for the whole stroke.
    void describe_stroke(Pass& pass);
    void describe_brush(Pass& pass, const Brush& brush, const BrushProfile& profile, bool reads, bool erase,
                        std::optional<Rgba8> only_over = std::nullopt) const;
    void bind_stamp_textures(Pass& pass, int stage, const gl::GlTexture* blurred = nullptr,
                             const gl::GlTexture* laid = nullptr, Point2i laid_origin = {});
    void bind_stamp_inputs(Pass& pass, int stage, const BrushProfile& profile, bool reads,
                           const gl::GlTexture* before, const gl::GlTexture* blurred = nullptr,
                           const gl::GlTexture* laid = nullptr, Point2i laid_origin = {});
    // Writes the stamp, and returns the area it covers.
    RectI paint_stamp(const StampPlan& plan);
    // Writes stamps of a hard tip, many at a time.
    void paint_hard(std::span<const StampPlan> plans);
    // Has `plan` work out the stamps of a step of the stroke and paints them.
    RectI plan_and_paint(const std::function<RectI(const BrushPlanner::Painter&)>& plan);
    // Computes the blurred picture of the stroke's source over `area`.
    void ensure_blurred(RectI area);
    [[nodiscard]] Rgba8 source_pixel(int x, int y);
    [[nodiscard]] bool ensure_scratch(gl::GlTexture& source, RectI area);
    [[nodiscard]] gl::GlTexture* ensure_laid_tile(int column, int row, RectI* chunk = nullptr);

    // Lays the floating contents over `region` of the canvas into the display.
    void compose(RectI region) const;
    [[nodiscard]] std::unique_ptr<gl::GlTexture> acquire_texture(
        int width, int height, bool exact = true,
        gl::GlTexture::Format format = gl::GlTexture::Format::Rgba8) const;
    [[nodiscard]] std::unique_ptr<gl::GlTexture> acquire_cleared_texture(
        int width, int height, Rgba8 fill, bool exact = true,
        gl::GlTexture::Format format = gl::GlTexture::Format::Rgba8) const;
    void release_texture(std::unique_ptr<gl::GlTexture>& texture) const;
    void clear_texture_pool() const;
    void mark_levels_stale(RectI region);
    // Brings the alpha weighted copy of the display up to date over stale regions.
    void update_weighted();
    // Brings the requested mip level (and any prerequisite lower levels) up to date.
    void update_levels(int level);
    [[nodiscard]] TextureHandle export_texture(const gl::GlTexture* shown, bool async);
    [[nodiscard]] const gl::GlTexture* copy_to_present(const gl::GlTexture& source,
                                                       std::array<std::unique_ptr<gl::GlTexture>, 2>& ring,
                                                       std::size_t& next_slot);
    [[nodiscard]] TextureHandle prepare_display_texture(int level, bool async);
    [[nodiscard]] bool apply_gpu_transform(int width, int height, int mode);
    // The area the floating contents reach on the canvas.
    [[nodiscard]] RectI floating_footprint() const;
    [[nodiscard]] bool upload_mask(std::unique_ptr<gl::GlTexture>& texture, int width, int height,
                                   const std::vector<std::uint8_t>& cells);

    [[nodiscard]] bool draw_art_rects(gl::GlTexture& target, Point2i origin, Rgba8 color,
                                      std::span<const RectI> rects, bool* drew = nullptr);
    [[nodiscard]] bool draw_art_patterns(gl::GlTexture& target, Point2i origin, const ShapeArt& art,
                                         const SelectionMask* clip, bool target_blank, bool* drew = nullptr);
    [[nodiscard]] bool draw_art_layers(gl::GlTexture& target, Point2i origin, const ShapeArt& art, bool* drew = nullptr);
    [[nodiscard]] bool draw_art_strokes(gl::GlTexture& target, Point2i origin, const ShapeArt& art,
                                        bool target_blank, bool* drew = nullptr);
    [[nodiscard]] bool draw_art(gl::GlTexture& target, Point2i origin, const ShapeArt& art,
                                const SelectionMask* clip, bool target_blank, bool* drew = nullptr);
    // Closes the gaps of `art` in `layer`, which sits at `origin`, into `repaired`.
    [[nodiscard]] bool repair_art(const gl::GlTexture& layer, gl::GlTexture& repaired, Point2i origin,
                                  const ShapeArt& art);
    // Lays `layer`, which sits at the top left of `region`, over the canvas at `opacity`.
    [[nodiscard]] bool blend_art(const gl::GlTexture& layer, RectI region, float opacity);
    // Whether the programs that paint `art` were built.
    [[nodiscard]] bool can_paint_art(const ShapeArt& art) const noexcept;

    // Floods on the card. Returns nothing when the card cannot hold what the
    // flood needs.
    [[nodiscard]] std::optional<RectI> fill_on_card(Point2i seed, Rgba8 color, const SelectionMask* clip);
    RectI fill_on_processor(Point2i seed, Rgba8 color, const SelectionMask* clip);

    // Declared first so it outlives everything that is drawn with it.
    std::shared_ptr<gl::GlContext> m_context;
    std::unique_ptr<gl::GlTexture> m_canvas;
    // A picture for samplers that are not used to read.
    std::unique_ptr<gl::GlTexture> m_dummy;
    std::unique_ptr<Programs> m_programs;
    DirtyRegions m_dirty;

    // The batches of squares kept since recording began, each read before it is changed.
    bool m_recording = false;
    std::vector<std::unique_ptr<gl::PendingRegionRead>> m_recorded;
    TileSet m_recorded_tiles;

    // The stroke under way.
    bool m_stroking = false;
    BrushParams m_params;
    std::optional<BrushPlanner> m_planner;
    bool m_clipped = false;
    bool m_reads = false;
    // Whether the stamp program holds this stroke's settings.
    bool m_stroke_described = false;
    RectI m_stroke_area;
    std::unique_ptr<gl::GlTexture> m_clip_texture;
    // The selection the clip texture holds.
    std::uint64_t m_clip_revision = 0;
    RectI m_clip_area;
    // The canvas as the stroke found it, filled in tile by tile as the stroke
    // reaches them.
    std::unordered_map<std::uint64_t, std::unique_ptr<gl::GlTexture>> m_source_tiles;
    TileSet m_captured;
    // The pixels under the stamp being laid.
    std::unique_ptr<gl::GlTexture> m_scratch;
    // How much ink a flat stroke has laid on each pixel.
    std::unordered_map<std::uint64_t, std::unique_ptr<gl::GlTexture>> m_laid_tiles;
    TileSet m_laid_done;
    std::unordered_map<std::uint64_t, std::unique_ptr<gl::GlTexture>> m_blurred_tiles;
    TileSet m_blurred_done;
    std::unique_ptr<gl::GlTexture> m_blur_a;
    std::unique_ptr<gl::GlTexture> m_blur_b;
    mutable std::vector<std::unique_ptr<gl::GlTexture>> m_texture_pool;
    mutable std::size_t m_pool_bytes = 0;
    mutable std::vector<gl::Int> m_scratch_ints;
    // The art shown, and the picture it is drawn in before its gaps are closed.
    Telemetry* m_telemetry = &Telemetry::off();
    std::unique_ptr<gl::GlTexture> m_art;
    std::unique_ptr<gl::GlTexture> m_art_drawn;
    std::unordered_map<std::uint64_t, PixelBuffer> m_pickup_tiles;

    // The floating contents, as the card holds them, and what it was given.
    bool m_floating = false;
    FloatingContents m_floating_state;
    std::optional<Rgba8> m_transparent;
    std::unique_ptr<gl::GlTexture> m_floating_content;
    std::unique_ptr<gl::GlTexture> m_floating_mask;
    std::unique_ptr<gl::GlTexture> m_floating_origin;
    // The canvas with the floating contents over it, and the part of it that
    // is out of date.
    mutable std::unique_ptr<gl::GlTexture> m_display;
    mutable DirtyRegions m_display_stale;
    mutable std::unique_ptr<gl::GlTexture> m_reduced;
    // The display averaged down by 2 once, twice and so on, and the parts of
    // the canvas that have changed since each level was built.
    std::vector<std::unique_ptr<gl::GlTexture>> m_levels;
    std::vector<DirtyRegions> m_level_stale;
    // For a translucent picture, the display and its averaged copies again with
    // each color weighted by its alpha, which is what the texture handed over
    // holds.
    bool m_translucent = false;
    std::unique_ptr<gl::GlTexture> m_weighted;
    DirtyRegions m_weighted_stale;
    std::vector<std::unique_ptr<gl::GlTexture>> m_weighted_levels;
    std::vector<DirtyRegions> m_weighted_levels_stale;

    struct RetiredTexture {
        std::unique_ptr<gl::GlTexture> texture;
        int frames_left = 0;
    };
    std::array<std::unique_ptr<gl::GlTexture>, 2> m_present_display;
    std::size_t m_present_display_slot = 0;
    std::array<std::unique_ptr<gl::GlTexture>, 2> m_present_art;
    std::size_t m_present_art_slot = 0;
    std::vector<RetiredTexture> m_retired_present;
};

}  // namespace lsp
