#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <vector>

#include <slint.h>

#include "render/preview_cache.hpp"
#include "util/diag/debug_stats.hpp"

namespace lsp {

// A tile image and the document area it covers. `clip` is the part of the
// image that fills the area.
struct TilePlacement {
    slint::Image image;
    PreviewKey key;
    std::uint64_t revision = 0;
    RectI area;
    RectI clip;
    int bleed_x = 0;
    int bleed_y = 0;
    bool pixelated = false;
};

// Whether two placements show the same picture in the same place.
[[nodiscard]] inline bool same_picture(const TilePlacement& a, const TilePlacement& b) {
    return a.key == b.key && a.revision == b.revision && a.area == b.area && a.clip == b.clip &&
           a.bleed_x == b.bleed_x && a.bleed_y == b.bleed_y && a.pixelated == b.pixelated;
}

struct CanvasPresentation {
    std::vector<TilePlacement> tiles;
    bool ready = false;
    bool failed = false;
};

// Turns the document into the tile images the canvas shows, and keeps them
// current as the document is edited.
class SlintBridge {
public:
    SlintBridge();
    ~SlintBridge();
    void shutdown();
    // `wake` is called when more work is waiting, `present` when the tiles changed.
    void attach(std::function<void()> wake, std::function<void()> present);
    // Where the bridge reports its work to. Must outlive the bridge's use.
    void set_diagnostics(Diagnostics diagnostics);
    void upload(const PixelSource& source, RectI region, std::uint64_t generation);
    void upload(const PixelSource& source, std::span<const RectI> regions, std::uint64_t generation);
    bool set_zoom(float zoom, float dpr);
    void set_view(const PixelSource& source, RectI view);
    // Treats the picture as changing right now, which keeps tile work short.
    void mark_moving();
    void poll(const PixelSource& source);
    // Whether every tile the view needs has been generated.
    [[nodiscard]] bool idle() const;
    [[nodiscard]] float zoom() const;
    [[nodiscard]] float device_ratio() const;
    [[nodiscard]] const CanvasPresentation& presentation() const;
    [[nodiscard]] std::size_t cache_bytes() const;

private:
    struct State;
    std::shared_ptr<State> m_state;
};

[[nodiscard]] slint::Image image_from(const PixelBuffer& source, const Diagnostics& diagnostics = {});
// The part of `source` inside `region`.
[[nodiscard]] slint::Image image_from(const PixelBuffer& source, RectI region, const Diagnostics& diagnostics = {});

}  // namespace lsp
