#pragma once

#include <string>

#include "util/types.hpp"

namespace lsp {

enum class ShapeId {
    Line,
    Curve,
    Oval,
    Rectangle,
    RoundedRect,
    Polygon,
    Triangle,
    RightTriangle,
    Diamond,
    Pentagon,
    Hexagon,
    ArrowRight,
    ArrowLeft,
    ArrowUp,
    ArrowDown,
    Star4,
    Star5,
    Star6,
    CalloutRounded,
    CalloutOval,
    CalloutCloud,
    Heart,
    Lightning,
};

// How the outline or fill of a shape is painted.
enum class ShapeTexture { None, Solid, Crayon, Marker, Oil, NaturalPencil, Watercolor };

inline constexpr int kMinShapeThickness = 1;
inline constexpr int kMaxShapeThickness = 32;
inline constexpr float kGlyphCornerRadius = 8.0f;
inline constexpr int kDefaultCornerRadius = 32;

struct ShapeOptions {
    ShapeId kind = ShapeId::Rectangle;
    ShapeTexture outline = ShapeTexture::Solid;
    ShapeTexture fill = ShapeTexture::None;
    int thickness = kMinShapeThickness;
    int corner_radius = kDefaultCornerRadius;
    float opacity = 1.0f;
};

struct TextOptions {
    std::string family = "DejaVu Sans";
    float size = 16.0f;
    bool bold = false;
    bool italic = false;
    bool underline = false;
    bool strikethrough = false;
    bool opaque_background = false;
    Rgba8 background = kWhite;
};

struct TextStyle {
    bool bold = false;
    bool italic = false;
    bool underline = false;
    bool strikethrough = false;
    Rgba8 color{0, 0, 0, kChannelMax};
    friend bool operator==(const TextStyle&, const TextStyle&) = default;
};

}  // namespace lsp
