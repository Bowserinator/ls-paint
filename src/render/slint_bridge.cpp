#include "render/slint_bridge.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <map>
#include <optional>
#include <utility>

#include "platform/memory_info.hpp"
#include "util/diag/debug_stats.hpp"

namespace lsp {
namespace {

// How often the memory still available is asked for again.
constexpr int kMemoryCheckSeconds = 5;

class SlintTileStorage final : public TilePixelStorage {
public:
    SlintTileStorage(int width, int height)
        : m_buffer(static_cast<std::uint32_t>(width), static_cast<std::uint32_t>(height)) {
        static_assert(sizeof(Rgba8) == sizeof(slint::Rgba8Pixel));
    }

    [[nodiscard]] int width() const noexcept override { return static_cast<int>(m_buffer.width()); }
    [[nodiscard]] int height() const noexcept override { return static_cast<int>(m_buffer.height()); }
    [[nodiscard]] Rgba8* data() noexcept override { return reinterpret_cast<Rgba8*>(m_buffer.begin()); }
    [[nodiscard]] const Rgba8* data() const noexcept override { return reinterpret_cast<const Rgba8*>(m_buffer.begin()); }
    [[nodiscard]] std::size_t byte_size() const noexcept override {
        return static_cast<std::size_t>(m_buffer.width()) * static_cast<std::size_t>(m_buffer.height()) *
               sizeof(Rgba8);
    }
    [[nodiscard]] slint::Image image() const { return slint::Image(m_buffer); }

private:
    slint::SharedPixelBuffer<slint::Rgba8Pixel> m_buffer;
};

class SlintTileStorageFactory final : public TileStorageFactory {
public:
    [[nodiscard]] std::shared_ptr<TilePixelStorage> create(int width, int height) const override {
        return std::make_shared<SlintTileStorage>(width, height);
    }
};

slint::Image image_from_tile(const PreviewTile& tile, const Diagnostics& diagnostics) {
    const ScopedPhase timing(diagnostics, Phase::Images);
    diagnostics.bump(Counters::TileImage);
    if (const auto* slint_storage = dynamic_cast<const SlintTileStorage*>(tile.storage.get()))
        return slint_storage->image();
    slint::SharedPixelBuffer<slint::Rgba8Pixel> pixels(static_cast<std::uint32_t>(tile.width),
                                                     static_cast<std::uint32_t>(tile.height));
    if (tile.data() != nullptr && tile.width > 0 && tile.height > 0)
        std::memcpy(pixels.begin(), tile.data(),
                    static_cast<std::size_t>(tile.width) * static_cast<std::size_t>(tile.height) * sizeof(Rgba8));
    return slint::Image(std::move(pixels));
}

}  // namespace

struct SlintBridge::State {
    struct Picture {
        std::uint64_t revision = 0;
        slint::Image image;
    };

    Diagnostics diagnostics;
    PreviewCache cache{kPreviewCacheBytes, std::make_shared<SlintTileStorageFactory>()};
    std::map<PreviewKey, Picture> pictures;
    std::function<void()> wake;
    std::function<void()> present;
    CanvasPresentation published;
    RectI area;
    float zoom = 1.0f, dpr = 1.0f;
    std::chrono::steady_clock::time_point moved;
    std::uint64_t shown_version = 0;
    double shown_scale = 0;
    bool busy = false, scheduled = false, alive = true, republish = true;
    std::optional<std::size_t> available_memory;
    std::chrono::steady_clock::time_point memory_checked;

    // Sizes the cache to the view, so that a small window does not hold a
    // large cache and a low-memory machine is not asked for more than it has.
    // The size only changes when it has moved by a quarter, so a view that
    // drifts does not make the cache give up tiles over and over.
    void fit_budget(RectI view, double scale) {
        const auto now = std::chrono::steady_clock::now();
        if (memory_checked == std::chrono::steady_clock::time_point{} ||
            now - memory_checked >= std::chrono::seconds(kMemoryCheckSeconds)) {
            available_memory = available_memory_bytes();
            memory_checked = now;
        }
        const double pixels = double(view.width) * scale * double(view.height) * scale;
        const std::size_t wanted =
            PreviewCache::budget_for_view(static_cast<std::int64_t>(std::min(pixels, 1e12)), available_memory);
        const std::size_t held = cache.budget();
        const std::size_t change = wanted > held ? wanted - held : held - wanted;
        if (change > held / 4) cache.set_budget(wanted);
    }

    [[nodiscard]] bool moving() const {
        return std::chrono::steady_clock::now() - moved < std::chrono::milliseconds(kRenderStillMilliseconds);
    }

    void publish() {
        const ScopedPhase timing(diagnostics, Phase::Publish);
        const double scale = double(zoom) * dpr;
        if (!republish && cache.version() == shown_version && scale == shown_scale) return;
        shown_version = cache.version();
        shown_scale = scale;
        std::map<PreviewKey, Picture> kept;
        std::vector<TilePlacement> tiles;
        for (const PreviewPatch& patch : cache.plan()) {
            const PreviewKey key = patch.tile->key;
            auto it = kept.find(key);
            if (it == kept.end()) {
                const auto old = pictures.find(key);
                Picture picture = old != pictures.end() && old->second.revision == patch.tile->revision
                                      ? std::move(old->second)
                                      : Picture{patch.tile->revision, image_from_tile(*patch.tile, diagnostics)};
                it = kept.emplace(key, std::move(picture)).first;
            }
            tiles.push_back({it->second.image, key, patch.tile->revision, patch.area, patch.clip,
                             patch.bleed_x, patch.bleed_y, scale >= 1.0 && key.level == 0});
        }
        pictures = std::move(kept);

        bool changed = republish || tiles.size() != published.tiles.size();
        for (std::size_t i = 0; !changed && i < tiles.size(); ++i) changed = !same_picture(tiles[i], published.tiles[i]);
        const bool ready = published.ready || !tiles.empty();
        const bool failed = cache.failed();
        if (ready != published.ready || failed != published.failed) changed = true;
        if (!changed) return;
        republish = false;
        published.tiles = std::move(tiles);
        published.ready = ready;
        published.failed = failed;
        if (present) present();
    }
};

SlintBridge::SlintBridge() : m_state(std::make_shared<State>()) {}

SlintBridge::~SlintBridge() { shutdown(); }

void SlintBridge::shutdown() {
    if (!m_state || !m_state->alive) return;
    m_state->alive = false;
    m_state->wake = {};
    m_state->present = {};
}

void SlintBridge::attach(std::function<void()> wake, std::function<void()> present) {
    m_state->wake = std::move(wake);
    m_state->present = std::move(present);
}

void SlintBridge::upload(const PixelSource& source, RectI region, std::uint64_t generation) {
    upload(source, std::span<const RectI>(&region, 1), generation);
}

void SlintBridge::upload(const PixelSource& source, std::span<const RectI> regions, std::uint64_t generation) {
    const ScopedPhase timing(m_state->diagnostics, Phase::Upload);
    auto& state = *m_state;
    if (state.cache.generation() != generation || state.cache.bounds() != source.bounds()) {
        state.cache.reset(source.bounds(), generation);
        state.pictures.clear();
        state.published = {};
        state.republish = true;
    } else {
        const ScopedPhase invalidating(state.diagnostics, Phase::Invalidate);
        state.cache.invalidate(source, regions);
    }
    poll(source);
}

bool SlintBridge::set_zoom(float zoom, float dpr) {
    if (!std::isfinite(zoom) || zoom <= 0) zoom = 1.0f;
    if (!std::isfinite(dpr) || dpr <= 0) dpr = 1.0f;
    if (zoom == m_state->zoom && dpr == m_state->dpr) return false;
    m_state->zoom = zoom;
    m_state->dpr = dpr;
    m_state->moved = std::chrono::steady_clock::now();
    return true;
}

void SlintBridge::mark_moving() { m_state->moved = std::chrono::steady_clock::now(); }

void SlintBridge::set_view(const PixelSource& source, RectI view) {
    if (view != m_state->area) m_state->moved = std::chrono::steady_clock::now();
    m_state->area = view;
    poll(source);
}

void SlintBridge::poll(const PixelSource& source) {
    const ScopedPhase timing(m_state->diagnostics, Phase::Poll);
    auto& state = *m_state;
    if (!state.alive || state.cache.bounds().empty() || state.cache.bounds() != source.bounds()) return;
    const RectI area = (state.area.empty() ? source.bounds() : state.area).intersected(source.bounds());
    state.cache.demand(area, double(state.zoom) * state.dpr);
    state.fit_budget(area, double(state.zoom) * state.dpr);
    const bool moving = state.moving();
    {
        const ScopedPhase building(state.diagnostics, Phase::Build);
        state.busy = state.cache.build(
            source, std::chrono::milliseconds(moving ? kRenderBusyMilliseconds : kRenderIdleMilliseconds));
    }
    state.publish();
    if (!state.busy || state.scheduled || !state.wake) return;
    state.scheduled = true;
    const std::weak_ptr<State> weak = m_state;
    slint::Timer::single_shot(std::chrono::milliseconds(moving ? 8 : 0), [weak] {
        const auto owner = weak.lock();
        if (!owner || !owner->alive) return;
        owner->scheduled = false;
        if (owner->wake) owner->wake();
    });
}

void SlintBridge::set_diagnostics(Diagnostics diagnostics) { m_state->diagnostics = diagnostics; }

bool SlintBridge::idle() const { return !m_state->busy; }
float SlintBridge::zoom() const { return m_state->zoom; }
float SlintBridge::device_ratio() const { return m_state->dpr; }
const CanvasPresentation& SlintBridge::presentation() const { return m_state->published; }
std::size_t SlintBridge::cache_bytes() const { return m_state->cache.bytes(); }

slint::Image image_from(const PixelBuffer& source, RectI region, const Diagnostics& diagnostics) {
    const ScopedPhase timing(diagnostics, Phase::Images);
    region = region.intersected(source.bounds());
    diagnostics.bump(Counters::ImageFrom);
    diagnostics.bump(Counters::TileImage);
    slint::SharedPixelBuffer<slint::Rgba8Pixel> pixels(static_cast<std::uint32_t>(region.width),
                                                     static_cast<std::uint32_t>(region.height));
    static_assert(sizeof(Rgba8) == sizeof(slint::Rgba8Pixel));
    auto* out = pixels.begin();
    if (region.x == 0 && region.width == source.width()) {
        for (int index = 0; index < source.band_count(); ++index) {
            const RectI rows = source.band_rows(index);
            const int top = std::max(rows.y, region.y);
            const int bottom = std::min(rows.bottom(), region.bottom());
            if (top >= bottom) continue;
            const std::size_t count = static_cast<std::size_t>(bottom - top) * static_cast<std::size_t>(region.width);
            const std::size_t offset = static_cast<std::size_t>(top - rows.y) * static_cast<std::size_t>(region.width);
            std::memcpy(out, source.band(index)->data() + offset, count * sizeof(Rgba8));
            out += count;
        }
    } else {
        for (int y = region.y; y < region.bottom(); ++y) {
            std::memcpy(out, source.row(y).data() + region.x, static_cast<std::size_t>(region.width) * sizeof(Rgba8));
            out += region.width;
        }
    }
    return slint::Image(std::move(pixels));
}

slint::Image image_from(const PixelBuffer& source, const Diagnostics& diagnostics) {
    return image_from(source, source.bounds(), diagnostics);
}

}  // namespace lsp
