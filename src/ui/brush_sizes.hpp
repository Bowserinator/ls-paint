#pragma once

#include <algorithm>
#include <array>
#include <cstddef>

#include "appwindow.h"
#include "drawing/brushes/brush.hpp"
#include "ui/slint_converters.hpp"
#include "util/math.hpp"

namespace lsp {

// Keeps a size for every brush type. The window holds the one of the type in
// hand.
class BrushSizes {
public:
    using Values = std::array<int, kBrushKindCount>;

    explicit BrushSizes(AppWindow& window) : m_window(window), m_kind(picked()) {
        m_sizes.fill(options().get_brush_size());
    }

    // To be called as soon as another brush type is picked.
    void follow_kind() {
        m_sizes[index(m_kind)] = options().get_brush_size();
        m_kind = picked();
        options().set_brush_size(m_sizes[index(m_kind)]);
    }

    // Every type's size in whole pixels, in the order of the types.
    [[nodiscard]] Values values() const {
        Values values{};
        std::transform(m_sizes.begin(), m_sizes.end(), values.begin(),
                       [](float size) { return round_to_int(size); });
        values[index(m_kind)] = round_to_int(options().get_brush_size());
        return values;
    }

    // Takes over `values` along with the brush type picked now.
    void restore(const Values& values) {
        std::transform(values.begin(), values.end(), m_sizes.begin(),
                       [](int size) { return static_cast<float>(size); });
        m_kind = picked();
        options().set_brush_size(m_sizes[index(m_kind)]);
    }

private:
    [[nodiscard]] static std::size_t index(BrushKind kind) { return static_cast<std::size_t>(kind); }
    [[nodiscard]] const ToolOptions& options() const { return m_window.global<ToolOptions>(); }
    [[nodiscard]] BrushKind picked() const { return brush_from_slint(options().get_brush_kind()); }

    AppWindow& m_window;
    BrushKind m_kind;
    std::array<float, kBrushKindCount> m_sizes{};
};

}  // namespace lsp
