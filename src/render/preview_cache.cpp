#include "render/preview_cache.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <new>

#include "util/math.hpp"
#include "util/geometry.hpp"

namespace lsp {
namespace {

class VectorTileStorage final : public TilePixelStorage {
public:
    VectorTileStorage(int width, int height)
        : m_width(width),
          m_height(height),
          m_pixels(static_cast<std::size_t>(width) * static_cast<std::size_t>(height)) {}

    [[nodiscard]] int width() const noexcept override { return m_width; }
    [[nodiscard]] int height() const noexcept override { return m_height; }
    [[nodiscard]] Rgba8* data() noexcept override { return m_pixels.data(); }
    [[nodiscard]] const Rgba8* data() const noexcept override { return m_pixels.data(); }
    [[nodiscard]] std::size_t byte_size() const noexcept override { return m_pixels.size() * sizeof(Rgba8); }

private:
    int m_width = 0;
    int m_height = 0;
    std::vector<Rgba8> m_pixels;
};

class DefaultTileStorageFactory final : public TileStorageFactory {
public:
    [[nodiscard]] std::shared_ptr<TilePixelStorage> create(int width, int height) const override {
        return std::make_shared<VectorTileStorage>(width, height);
    }
};

std::shared_ptr<const TileStorageFactory> default_storage_factory() {
    static const auto instance = std::make_shared<DefaultTileStorageFactory>();
    return instance;
}

RectI clip_of(const PreviewTile& tile, RectI area) {
    const int factor = 1 << tile.key.level;
    const int left = (area.x - tile.area.x) / factor;
    const int top = (area.y - tile.area.y) / factor;
    const int right = std::min(tile.width, ceil_div(area.right() - tile.area.x, factor));
    const int bottom = std::min(tile.height, ceil_div(area.bottom() - tile.area.y, factor));
    return {left, top, right - left, bottom - top};
}

}  // namespace

PreviewCache::PreviewCache(std::size_t budget, std::shared_ptr<const TileStorageFactory> storage_factory)
    : m_storage_factory(storage_factory ? std::move(storage_factory) : default_storage_factory()),
      m_budget(budget) {}

std::size_t PreviewCache::budget_for_view(std::int64_t view_pixels, std::optional<std::size_t> available_memory) {
    const auto screenful = static_cast<std::size_t>(std::max<std::int64_t>(view_pixels, 0)) * sizeof(Rgba8);
    std::size_t budget = std::clamp(screenful * kPreviewCacheScreenfuls, kPreviewCacheMinBytes, kPreviewCacheBytes);
    if (available_memory)
        budget = std::min(budget, std::max(kPreviewCacheMinBytes, *available_memory / kPreviewMemoryShareDivisor));
    return budget;
}

void PreviewCache::set_budget(std::size_t budget) {
    if (budget == m_budget) return;
    m_budget = budget;
    make_room(0, m_overview, false);
}

void PreviewCache::reset(RectI bounds, std::uint64_t generation) {
    m_entries.clear();
    m_wanted.clear();
    m_bounds = bounds;
    m_view = {};
    m_generation = generation;
    m_overview = {};
    while (ceil_div(std::max(bounds.width, bounds.height), 1 << m_overview.level) > kOverviewEdge)
        ++m_overview.level;
    m_level = m_overview.level;
    m_asked_level = -1;
    m_failed = false;
    ++m_changes;
}

RectI PreviewCache::core(PreviewKey key) const {
    const int side = kDisplayTileSize << key.level;
    return RectI{key.column * side, key.row * side, side, side}.intersected(m_bounds);
}

RectI PreviewCache::samples(PreviewKey key) const {
    const RectI area = core(key);
    const int gutter = kPreviewGutter << key.level;
    return RectI{area.x - gutter, area.y - gutter, area.width + 2 * gutter, area.height + 2 * gutter}
        .intersected(m_bounds);
}

RectI PreviewCache::extent(PreviewKey key) const {
    const RectI area = samples(key);
    const int factor = 1 << key.level;
    return {0, 0, ceil_div(area.width, factor), ceil_div(area.height, factor)};
}

std::size_t PreviewCache::bytes() const {
    std::size_t result = 0;
    for (const auto& [key, entry] : m_entries)
        if (entry.tile && entry.tile->storage) result += entry.tile->storage->byte_size();
    return result;
}

void PreviewCache::ensure_writable_tile(Entry& entry) {
    if (!entry.published || !entry.tile || !entry.tile->storage) return;
    auto fresh = std::make_shared<PreviewTile>(*entry.tile);
    fresh->storage = m_storage_factory->create(fresh->width, fresh->height);
    if (fresh->storage && entry.tile->storage->data() != nullptr) {
        std::memcpy(fresh->storage->data(), entry.tile->storage->data(), entry.tile->storage->byte_size());
    }
    entry.tile = std::move(fresh);
    entry.published = false;
}

bool PreviewCache::make_room(std::size_t extra, PreviewKey keep, bool new_entry) {
    while (bytes() + extra > m_budget || (new_entry && m_entries.size() >= kRenderMaxEntries)) {
        auto victim = m_entries.end();
        for (auto it = m_entries.begin(); it != m_entries.end(); ++it) {
            if (it->first == m_overview || it->first == keep || it->second.used > m_pinned) continue;
            if (victim == m_entries.end() || it->second.used < victim->second.used) victim = it;
        }
        if (victim == m_entries.end()) return false;
        m_entries.erase(victim);
        ++m_changes;
    }
    return true;
}

PreviewCache::Entry* PreviewCache::ensure(PreviewKey key) {
    if (const auto it = m_entries.find(key); it != m_entries.end()) return &it->second;
    if (core(key).empty() || !make_room(0, key, true)) return nullptr;
    Entry& entry = m_entries[key];
    entry.stale = extent(key);
    return &entry;
}

void PreviewCache::refresh(PreviewKey key, Entry& entry, RectI region, const PixelSource& source) {
    const int factor = 1 << key.level;
    const RectI area = samples(key);
    const RectI input = RectI{area.x + region.x * factor, area.y + region.y * factor, region.width * factor,
                              region.height * factor}.intersected(area);
    if (input.empty()) return;
    ensure_writable_tile(entry);
    if (!entry.tile || !entry.tile->storage || entry.tile->storage->data() == nullptr) return;
    Rgba8* dst = entry.tile->storage->data() +
                 static_cast<std::ptrdiff_t>(grid_index(region.x, region.y, entry.tile->width));
    // A source that can average the pixels itself hands over only the result.
    if (const PixelBuffer ready = factor > 1 ? source.read_reduced(input, factor) : PixelBuffer{};
        ready.width() == ceil_div(input.width, factor) && ready.height() == ceil_div(input.height, factor) &&
        ready.width() > 0) {
        for (int row = 0; row < ready.height(); ++row) {
            const auto src_row = ready.row(row);
            std::copy_n(src_row.data(), ready.width(), dst + static_cast<std::ptrdiff_t>(row) * entry.tile->width);
        }
    } else {
        // Only the pixels this part of the tile is made from are read.
        const PixelBuffer window = source.read(input);
        if (window.width() != input.width || window.height() != input.height) return;
        box_reduced_into(window, window.bounds(), factor, dst, entry.tile->width);
    }
    entry.tile->revision = ++m_serial;
    if (entry.complete) entry.published = true;
    ++m_changes;
}

bool PreviewCache::advance(PreviewKey key, Entry& entry, const PixelSource& source) {
    const RectI size = extent(key);
    try {
        if (!entry.tile) {
            const auto count = static_cast<std::size_t>(size.width) * static_cast<std::size_t>(size.height);
            if (!make_room(count * sizeof(Rgba8), key, false)) return false;
            auto tile = std::make_shared<PreviewTile>();
            tile->key = key;
            tile->area = samples(key);
            tile->width = size.width;
            tile->height = size.height;
            tile->storage = m_storage_factory->create(size.width, size.height);
            entry.tile = std::move(tile);
        }
        const RectI stale = entry.stale.intersected(size);
        if (!stale.empty()) {
            const std::size_t factor = std::size_t{1} << key.level;
            const std::size_t row_pixels = static_cast<std::size_t>(stale.width) * factor * factor;
            const int rows = static_cast<int>(
                std::clamp<std::size_t>(kRenderChunkBytes / sizeof(Rgba8) / row_pixels, 1, stale.height));
            refresh(key, entry, {stale.x, stale.y, stale.width, rows}, source);
            entry.stale = {stale.x, stale.y + rows, stale.width, stale.height - rows};
        }
        if (entry.stale.intersected(size).empty()) {
            entry.stale = {};
            entry.complete = true;
            entry.published = true;
            if (entry.tile->revision == 0) entry.tile->revision = ++m_serial;
            ++m_changes;
        }
        return true;
    } catch (const std::bad_alloc&) {
        m_failed = true;
        return false;
    }
}

void PreviewCache::invalidate(const PixelSource& source, RectI dirty) {
    invalidate(source, std::span<const RectI>(&dirty, 1));
}

void PreviewCache::invalidate(const PixelSource& source, std::span<const RectI> dirty) {
    if (dirty.empty() || source.bounds() != m_bounds) return;
    std::size_t budget = kPreviewPatchBytes / sizeof(Rgba8);
    const auto patch = [&](PreviewKey key, Entry& entry) {
        if (!entry.tile) return;
        const RectI area = samples(key);
        RectI hit;
        for (const RectI region : dirty) hit = hit.united(area.intersected(region));
        if (hit.empty()) return;
        const int factor = 1 << key.level;
        const int left = (hit.x - area.x) / factor;
        const int top = (hit.y - area.y) / factor;
        const RectI region = RectI{left, top, ceil_div(hit.right() - area.x, factor) - left,
                                   ceil_div(hit.bottom() - area.y, factor) - top}.intersected(extent(key));
        const std::size_t cost = static_cast<std::size_t>(region.width) * static_cast<std::size_t>(region.height) *
                                 static_cast<std::size_t>(factor) * static_cast<std::size_t>(factor);
        if (entry.complete && cost <= budget) {
            try {
                refresh(key, entry, region, source);
                budget -= cost;
                return;
            } catch (const std::bad_alloc&) {
                m_failed = true;
            }
        }
        entry.stale = entry.stale.united(region);
    };
    for (auto& [key, entry] : m_entries)
        if (entry.used > m_pinned) patch(key, entry);
    for (auto& [key, entry] : m_entries)
        if (entry.used <= m_pinned) patch(key, entry);
}

void PreviewCache::demand(RectI view, double scale) {
    m_view = view.intersected(m_bounds);
    if (!std::isfinite(scale) || scale <= 0.0) scale = 1.0;
    const double desired = std::max(0.0, std::log2(1.0 / scale));
    while (m_level < m_overview.level && desired > m_level + 1.15) ++m_level;
    while (m_level > 0 && desired < m_level - 0.15) --m_level;
    if (m_view == m_asked_view && m_level == m_asked_level) return;
    m_asked_view = m_view;
    m_asked_level = m_level;
    ++m_changes;

    m_wanted.clear();
    const int side = kDisplayTileSize << m_level;
    const auto add = [&](PreviewKey key) {
        if (m_wanted.size() < kRenderMaxEntries && std::ranges::find(m_wanted, key) == m_wanted.end())
            m_wanted.push_back(key);
    };
    const auto add_area = [&](RectI area) {
        for_each_tile(area.intersected(m_bounds), side, [&](int column, int row) { add({m_level, column, row}); });
    };
    add_area(m_view);
    add(m_overview);
    const int margin = kRenderPrefetchPixels << m_level;
    add_area({m_view.x - margin, m_view.y - margin, m_view.width + 2 * margin, m_view.height + 2 * margin});

    m_pinned = m_clock;
    for (const PreviewKey key : m_wanted)
        if (const auto it = m_entries.find(key); it != m_entries.end()) it->second.used = ++m_clock;
    for (const PreviewKey key : m_wanted)
        if (!m_entries.contains(key))
            if (Entry* entry = ensure(key)) entry->used = ++m_clock;
}

bool PreviewCache::build(const PixelSource& source, std::chrono::steady_clock::duration budget) {
    if (source.bounds() != m_bounds) return false;
    const auto started = std::chrono::steady_clock::now();
    for (const PreviewKey key : m_wanted) {
        const auto it = m_entries.find(key);
        if (it == m_entries.end()) continue;
        Entry& entry = it->second;
        while (!entry.complete || !entry.stale.empty()) {
            if (!advance(key, entry, source)) break;
            if (std::chrono::steady_clock::now() - started >= budget) return true;
        }
    }
    return false;
}

void PreviewCache::add_patch(std::vector<PreviewPatch>& patches, RectI area,
                             const std::shared_ptr<PreviewTile>& tile) const {
    const RectI clip = clip_of(*tile, area);
    patches.push_back({area, clip, area.right() < m_bounds.right() && clip.right() < tile->width ? 1 : 0,
                       area.bottom() < m_bounds.bottom() && clip.bottom() < tile->height ? 1 : 0, tile});
}

std::vector<PreviewPatch> PreviewCache::plan() const {
    std::vector<PreviewPatch> result;
    const int side = kDisplayTileSize << m_level;
    const auto done = [&](PreviewKey key) -> const Entry* {
        const auto it = m_entries.find(key);
        return it != m_entries.end() && it->second.complete ? &it->second : nullptr;
    };
    for_each_tile(m_view, side, [&](int column, int row) {
        const PreviewKey target{m_level, column, row};
        if (const Entry* entry = done(target)) {
            add_patch(result, core(target), entry->tile);
            return;
        }

        if (m_level > 0) {
            std::vector<PreviewPatch> finer;
            bool covered = true;
            for (int dy = 0; dy < 2 && covered; ++dy)
                for (int dx = 0; dx < 2 && covered; ++dx) {
                    const PreviewKey child{m_level - 1, column * 2 + dx, row * 2 + dy};
                    if (core(child).empty()) continue;
                    const Entry* entry = done(child);
                    if (entry) add_patch(finer, core(child), entry->tile);
                    covered = entry != nullptr;
                }
            if (covered && !finer.empty()) {
                result.insert(result.end(), finer.begin(), finer.end());
                return;
            }
        }

        PreviewKey key = target;
        for (++key.level, key.column /= 2, key.row /= 2; key.level <= m_overview.level;
             ++key.level, key.column /= 2, key.row /= 2)
            if (const Entry* entry = done(key)) {
                add_patch(result, core(target), entry->tile);
                return;
            }
    });
    return result;
}

}  // namespace lsp
