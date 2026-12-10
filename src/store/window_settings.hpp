#pragma once

#include <span>

#include "store/settings/repository.hpp"
#include "util/types.hpp"

namespace lsp {

// Restores reachable window geometry and saves any repaired settings.
[[nodiscard]] RectI restore_window_settings(SettingsRepository& settings, RectI defaults,
                                            std::span<const RectI> work_areas,
                                            bool position_supported = true);

}  // namespace lsp
