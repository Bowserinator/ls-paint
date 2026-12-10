#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include <slint.h>

#include "appwindow.h"
#include "drawing/brushes/brush.hpp"
#include "core/canvas_document.hpp"
#include "drawing/selection/selection_ops.hpp"
#include "drawing/tools/tool.hpp"
#include "drawing/tools/tool_options.hpp"
#include "util/color.hpp"
#include "util/types.hpp"

namespace lsp {

inline const slint::Color kWhiteColor = slint::Color::from_rgb_uint8(kChannelMax, kChannelMax, kChannelMax);

inline constexpr Rgba8 kCanvasViewColor{0xc5, 0xcf, 0xdf, kChannelMax};

inline constexpr std::array<EShapeKind, 23> kShapeGalleryOrder{
    EShapeKind::LINE,           EShapeKind::CURVE,         EShapeKind::OVAL,
    EShapeKind::RECTANGLE,      EShapeKind::ROUNDEDRECTANGLE, EShapeKind::POLYGON,
    EShapeKind::TRIANGLE,       EShapeKind::RIGHTTRIANGLE, EShapeKind::DIAMOND,
    EShapeKind::PENTAGON,       EShapeKind::HEXAGON,       EShapeKind::ARROWRIGHT,
    EShapeKind::ARROWLEFT,      EShapeKind::ARROWUP,       EShapeKind::ARROWDOWN,
    EShapeKind::STAR4,          EShapeKind::STAR5,         EShapeKind::STAR6,
    EShapeKind::CALLOUTROUNDED, EShapeKind::CALLOUTOVAL,   EShapeKind::CALLOUTCLOUD,
    EShapeKind::HEART,          EShapeKind::LIGHTNING};

[[nodiscard]] inline slint::Color to_slint(Rgba8 color) {
    return slint::Color::from_argb_uint8(color.a, color.r, color.g, color.b);
}

[[nodiscard]] inline Rgba8 to_rgba(slint::Color color) {
    return {color.red(), color.green(), color.blue(), kChannelMax};
}

[[nodiscard]] inline std::string color_text(const slint::Color& color) {
    return to_hex(to_rgba(color)).substr(1);
}

[[nodiscard]] inline std::optional<slint::Color> color_from_text(std::string_view text) {
    if (text.size() != kLongHexDigits) return std::nullopt;
    const std::optional<Rgba8> parsed = parse_color(text);
    if (!parsed) return std::nullopt;
    return to_slint(*parsed);
}

[[nodiscard]] inline PointerButton button_from(bool secondary) noexcept {
    return secondary ? PointerButton::Secondary : PointerButton::Primary;
}

[[nodiscard]] inline CanvasDocument::Rotation rotation_from_slint(ERotation rotation) noexcept {
    switch (rotation) {
        case ERotation::CCW90: return CanvasDocument::Rotation::Ccw90;
        case ERotation::R180: return CanvasDocument::Rotation::R180;
        case ERotation::CW90: break;
    }
    return CanvasDocument::Rotation::Cw90;
}

[[nodiscard]] inline SelectionShape shape_from_slint(ESelectionType type) noexcept {
    switch (type) {
        case ESelectionType::FREEHAND: return SelectionShape::Freehand;
        case ESelectionType::POLYGON: return SelectionShape::Polygon;
        case ESelectionType::RECTANGULAR: break;
    }
    return SelectionShape::Rectangular;
}

[[nodiscard]] inline ContentTransform transform_from_slint(EContentTransform transform) noexcept {
    switch (transform) {
        case EContentTransform::ROTATECCW90: return ContentTransform::RotateCcw90;
        case EContentTransform::ROTATE180: return ContentTransform::Rotate180;
        case EContentTransform::FLIPHORIZONTAL: return ContentTransform::FlipHorizontal;
        case EContentTransform::FLIPVERTICAL: return ContentTransform::FlipVertical;
        case EContentTransform::ROTATECW90: break;
    }
    return ContentTransform::RotateCw90;
}

[[nodiscard]] inline ToolId tool_from_slint(ETool tool) noexcept {
    switch (tool) {
        case ETool::SELECTION: return ToolId::Selection;
        case ETool::RESIZE: return ToolId::Resize;
        case ETool::ROTATE: return ToolId::Rotate;
        case ETool::PENCIL: return ToolId::Pencil;
        case ETool::BRUSH: return ToolId::Brush;
        case ETool::FILL: return ToolId::Fill;
        case ETool::SHAPE: return ToolId::Shape;
        case ETool::TEXT: return ToolId::Text;
        case ETool::ERASER: return ToolId::Eraser;
        case ETool::DROPPER: return ToolId::Dropper;
        case ETool::MAGNIFY: return ToolId::Magnify;
        case ETool::NONE: break;
    }
    return ToolId::None;
}

[[nodiscard]] inline ShapeId shape_from_slint(EShapeKind kind) noexcept {
    switch (kind) {
        case EShapeKind::LINE: return ShapeId::Line;
        case EShapeKind::CURVE: return ShapeId::Curve;
        case EShapeKind::OVAL: return ShapeId::Oval;
        case EShapeKind::RECTANGLE: return ShapeId::Rectangle;
        case EShapeKind::ROUNDEDRECTANGLE: return ShapeId::RoundedRect;
        case EShapeKind::POLYGON: return ShapeId::Polygon;
        case EShapeKind::TRIANGLE: return ShapeId::Triangle;
        case EShapeKind::RIGHTTRIANGLE: return ShapeId::RightTriangle;
        case EShapeKind::DIAMOND: return ShapeId::Diamond;
        case EShapeKind::PENTAGON: return ShapeId::Pentagon;
        case EShapeKind::HEXAGON: return ShapeId::Hexagon;
        case EShapeKind::ARROWRIGHT: return ShapeId::ArrowRight;
        case EShapeKind::ARROWLEFT: return ShapeId::ArrowLeft;
        case EShapeKind::ARROWUP: return ShapeId::ArrowUp;
        case EShapeKind::ARROWDOWN: return ShapeId::ArrowDown;
        case EShapeKind::STAR4: return ShapeId::Star4;
        case EShapeKind::STAR5: return ShapeId::Star5;
        case EShapeKind::STAR6: return ShapeId::Star6;
        case EShapeKind::CALLOUTROUNDED: return ShapeId::CalloutRounded;
        case EShapeKind::CALLOUTOVAL: return ShapeId::CalloutOval;
        case EShapeKind::CALLOUTCLOUD: return ShapeId::CalloutCloud;
        case EShapeKind::HEART: return ShapeId::Heart;
        case EShapeKind::LIGHTNING: return ShapeId::Lightning;
    }
    return ShapeId::Rectangle;
}

[[nodiscard]] inline BrushKind brush_from_slint(EBrushKind kind) noexcept {
    switch (kind) {
        case EBrushKind::BRUSH: return BrushKind::Brush;
        case EBrushKind::CALLIGRAPHY1: return BrushKind::Calligraphy1;
        case EBrushKind::CALLIGRAPHY2: return BrushKind::Calligraphy2;
        case EBrushKind::AIRBRUSH: return BrushKind::Airbrush;
        case EBrushKind::OIL: return BrushKind::Oil;
        case EBrushKind::CRAYON: return BrushKind::Crayon;
        case EBrushKind::MARKER: return BrushKind::Marker;
        case EBrushKind::NATURALPENCIL: return BrushKind::NaturalPencil;
        case EBrushKind::WATERCOLOR: return BrushKind::Watercolor;
        case EBrushKind::BLUR: return BrushKind::Blur;
        case EBrushKind::LIQUIFY: return BrushKind::Liquify;
    }
    return BrushKind::Brush;
}

[[nodiscard]] inline EBrushKind brush_to_slint(BrushKind kind) noexcept {
    switch (kind) {
        case BrushKind::Brush: return EBrushKind::BRUSH;
        case BrushKind::Calligraphy1: return EBrushKind::CALLIGRAPHY1;
        case BrushKind::Calligraphy2: return EBrushKind::CALLIGRAPHY2;
        case BrushKind::Airbrush: return EBrushKind::AIRBRUSH;
        case BrushKind::Oil: return EBrushKind::OIL;
        case BrushKind::Crayon: return EBrushKind::CRAYON;
        case BrushKind::Marker: return EBrushKind::MARKER;
        case BrushKind::NaturalPencil: return EBrushKind::NATURALPENCIL;
        case BrushKind::Watercolor: return EBrushKind::WATERCOLOR;
        case BrushKind::Blur: return EBrushKind::BLUR;
        case BrushKind::Liquify: return EBrushKind::LIQUIFY;
    }
    return EBrushKind::BRUSH;
}

[[nodiscard]] inline ShapeTexture texture_from_slint(EShapeTexture texture) noexcept {
    switch (texture) {
        case EShapeTexture::NONE: return ShapeTexture::None;
        case EShapeTexture::SOLID: return ShapeTexture::Solid;
        case EShapeTexture::CRAYON: return ShapeTexture::Crayon;
        case EShapeTexture::MARKER: return ShapeTexture::Marker;
        case EShapeTexture::OIL: return ShapeTexture::Oil;
        case EShapeTexture::NATURALPENCIL: return ShapeTexture::NaturalPencil;
        case EShapeTexture::WATERCOLOR: return ShapeTexture::Watercolor;
    }
    return ShapeTexture::None;
}

[[nodiscard]] inline slint::Image checkerboard_image(bool dark) {
    constexpr std::uint32_t kCheckerCell = 8;
    constexpr slint::Rgba8Pixel kCheckerLightA{0xff, 0xff, 0xff, 0xff};
    constexpr slint::Rgba8Pixel kCheckerLightB{0xcc, 0xcc, 0xcc, 0xff};
    constexpr slint::Rgba8Pixel kCheckerDarkA{0x4d, 0x4d, 0x4d, 0xff};
    constexpr slint::Rgba8Pixel kCheckerDarkB{0x38, 0x38, 0x38, 0xff};
    const std::uint32_t side = kCheckerCell * 2;
    slint::SharedPixelBuffer<slint::Rgba8Pixel> pixels(side, side);
    slint::Rgba8Pixel* out = pixels.begin();
    for (std::uint32_t y = 0; y < side; ++y) {
        for (std::uint32_t x = 0; x < side; ++x) {
            const bool first = ((x / kCheckerCell) + (y / kCheckerCell)) % 2 == 0;
            out[y * side + x] = dark ? (first ? kCheckerDarkA : kCheckerDarkB)
                                     : (first ? kCheckerLightA : kCheckerLightB);
        }
    }
    return slint::Image(std::move(pixels));
}

template <typename Handle>
[[nodiscard]] inline bool is_shown(const std::optional<Handle>& dialog) {
    return dialog && (*dialog)->window().is_visible();
}

template <typename Handle>
inline void hide_dialog(AppWindow& parent, std::optional<Handle>& dialog) {
    if (dialog) (*dialog)->hide();
    parent.invoke_focus_app();
}

inline void center_dialog(const AppWindow& parent, slint::Window& dialog) {
    const slint::PhysicalSize inner = dialog.size();
    if (inner.width == 0 || inner.height == 0) return;
    const slint::Window& window = parent.window();
    const slint::PhysicalPosition corner = window.position();
    const slint::PhysicalSize outer = window.size();
    const int x = corner.x + (static_cast<int>(outer.width) - static_cast<int>(inner.width)) / 2;
    const int y = corner.y + (static_cast<int>(outer.height) - static_cast<int>(inner.height)) / 2;
    dialog.set_position(slint::PhysicalPosition({x, y}));
}

}  // namespace lsp
