#pragma once

#include <cstdint>

namespace lsp {

// Per-presenter dirty flags for selective UI synchronization.
enum class ViewDirty : std::uint32_t {
    None = 0,
    Canvas = 1u << 0,
    Document = 1u << 1,
    Hover = 1u << 2,
    ToolFrame = 1u << 3,
    ShapeOverlay = 1u << 4,
    TextOverlay = 1u << 5,
    Title = 1u << 6,
    Ants = 1u << 7,
    Zoom = 1u << 8,
    All = (1u << 9) - 1u,
};

[[nodiscard]] constexpr ViewDirty operator|(ViewDirty a, ViewDirty b) noexcept {
    return static_cast<ViewDirty>(static_cast<std::uint32_t>(a) | static_cast<std::uint32_t>(b));
}

[[nodiscard]] constexpr ViewDirty operator&(ViewDirty a, ViewDirty b) noexcept {
    return static_cast<ViewDirty>(static_cast<std::uint32_t>(a) & static_cast<std::uint32_t>(b));
}

constexpr ViewDirty& operator|=(ViewDirty& a, ViewDirty b) noexcept {
    a = a | b;
    return a;
}

[[nodiscard]] constexpr ViewDirty operator~(ViewDirty a) noexcept {
    return static_cast<ViewDirty>((~static_cast<std::uint32_t>(a)) & static_cast<std::uint32_t>(ViewDirty::All));
}

[[nodiscard]] constexpr bool has_dirty(ViewDirty flags, ViewDirty target) noexcept {
    return static_cast<std::uint32_t>(flags & target) != 0;
}

// Accumulates pending presenter updates across coalesced UI events.
class ViewSync {
public:
    void mark(ViewDirty flags) noexcept { m_dirty |= flags; }

    [[nodiscard]] ViewDirty take_all() noexcept {
        const ViewDirty pending = m_dirty;
        m_dirty = ViewDirty::None;
        return pending;
    }

    [[nodiscard]] ViewDirty peek() const noexcept { return m_dirty; }
    void clear() noexcept { m_dirty = ViewDirty::None; }

private:
    ViewDirty m_dirty = ViewDirty::None;
};

}  // namespace lsp
