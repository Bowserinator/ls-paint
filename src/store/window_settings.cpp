#include "store/window_settings.hpp"

#include "core/limits.hpp"

#include <algorithm>
#include <cstdint>

namespace lsp {

RectI restore_window_settings(SettingsRepository& settings, RectI defaults, std::span<const RectI> work_areas,
                              bool position_supported) {
    constexpr int kMinWidth = 620;
    constexpr int kMinHeight = 240;
    defaults.width = std::clamp(defaults.width, kMinWidth, kMaxImageDimension);
    defaults.height = std::clamp(defaults.height, kMinHeight, kMaxImageDimension);
    RectI geometry{settings.find(settings::window_x).value_or(defaults.x),
                   settings.find(settings::window_y).value_or(defaults.y),
                   std::clamp(settings.find(settings::window_width).value_or(defaults.width),
                              kMinWidth, kMaxImageDimension),
                   std::clamp(settings.find(settings::window_height).value_or(defaults.height),
                              kMinHeight, kMaxImageDimension)};

    const RectI* screen = nullptr;
    std::int64_t best_overlap = -1;
    for (const RectI& area : work_areas) {
        if (area.empty()) continue;
        const std::int64_t overlap = position_supported ? geometry.overlap_area(area) : area.overlap_area(area);
        if (overlap > best_overlap) {
            screen = &area;
            best_overlap = overlap;
        }
    }
    if (screen) {
        geometry.width = std::min(geometry.width, screen->width);
        geometry.height = std::min(geometry.height, screen->height);
        geometry.x = static_cast<int>(std::clamp<std::int64_t>(geometry.x, screen->x,
            std::int64_t(screen->x) + screen->width - geometry.width));
        geometry.y = static_cast<int>(std::clamp<std::int64_t>(geometry.y, screen->y,
            std::int64_t(screen->y) + screen->height - geometry.height));
    } else {
        geometry = defaults;
    }

    bool repaired = false;
    repaired = settings.set(settings::window_width, geometry.width) || repaired;
    repaired = settings.set(settings::window_height, geometry.height) || repaired;
    if (position_supported && screen) {
        repaired = settings.set(settings::window_x, geometry.x) || repaired;
        repaired = settings.set(settings::window_y, geometry.y) || repaired;
    } else {
        repaired = settings.erase(settings::window_x) || repaired;
        repaired = settings.erase(settings::window_y) || repaired;
    }
    if (repaired) settings.commit();
    return geometry;
}

}  // namespace lsp
