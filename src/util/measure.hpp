#pragma once

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>

#include "util/strings.hpp"

// Lengths of a picture in the units it can be measured in.
namespace lsp {

enum class LengthUnit { Pixels, Inches, Centimeters };

inline constexpr double kPixelsPerCentimeter = 47.2;
inline constexpr double kCentimetersPerInch = 2.54;
inline constexpr double kPixelsPerInch = kPixelsPerCentimeter * kCentimetersPerInch;

[[nodiscard]] constexpr double pixels_per(LengthUnit unit) {
    switch (unit) {
        case LengthUnit::Inches: return kPixelsPerInch;
        case LengthUnit::Centimeters: return kPixelsPerCentimeter;
        case LengthUnit::Pixels: break;
    }
    return 1.0;
}

// `pixels` written in `unit`: whole pixels, or two decimals otherwise.
[[nodiscard]] inline std::string format_length(int pixels, LengthUnit unit) {
    if (unit == LengthUnit::Pixels) return std::to_string(pixels);
    char text[32];
    const std::to_chars_result written = std::to_chars(text, text + sizeof(text), pixels / pixels_per(unit),
                                                       std::chars_format::fixed, 2);
    return std::string(text, written.ptr);
}

// The whole number of pixels closest to `text` read in `unit`. Empty unless it
// is a number giving between 1 and `limit` pixels. Pixels must be whole; the
// other units accept either decimal separator.
[[nodiscard]] inline std::optional<int> parse_length(std::string_view text, LengthUnit unit, int limit) {
    if (unit == LengthUnit::Pixels) {
        const std::optional<int> pixels = parse_int(text);
        if (!pixels || *pixels < 1 || *pixels > limit) return std::nullopt;
        return pixels;
    }
    std::string number(text);
    std::ranges::replace(number, ',', '.');
    double value = 0.0;
    const char* end = number.data() + number.size();
    const std::from_chars_result parsed = std::from_chars(number.data(), end, value, std::chars_format::fixed);
    if (parsed.ec != std::errc{} || parsed.ptr != end || !std::isfinite(value)) return std::nullopt;
    const double pixels = std::round(value * pixels_per(unit));
    if (pixels < 1.0 || pixels > limit) return std::nullopt;
    return static_cast<int>(pixels);
}

[[nodiscard]] constexpr bool is_length_character(char32_t character, LengthUnit unit) {
    if (character >= U'0' && character <= U'9') return true;
    return unit != LengthUnit::Pixels && (character == U'.' || character == U',');
}

// Whether a key press would put something into a length that does not belong
// there. Keys that type nothing, such as arrows and Backspace, are let through.
[[nodiscard]] inline bool types_non_length(std::string_view key, LengthUnit unit) {
    if (key.empty()) return false;
    std::size_t index = 0;
    const std::uint32_t character = next_codepoint(key, index);
    const bool control = character < 0x20 || character == 0x7F;
    // Where the toolkit puts the keys that have no character.
    const bool special = character >= 0xF700 && character <= 0xF8FF;
    return !control && !special && !is_length_character(character, unit);
}

// `text` cut down to what a length in `unit` can hold: digits, and one decimal
// separator where fractions are allowed. A length over `limit` pixels becomes
// the limit.
[[nodiscard]] inline std::string clamped_length_text(std::string_view text, LengthUnit unit, int limit) {
    std::string kept;
    bool separated = false;
    for (const char letter : text) {
        const bool separator = letter == '.' || letter == ',';
        // Pixels are whole, so a fraction is dropped rather than joined on.
        if (separator && unit == LengthUnit::Pixels) break;
        if (!is_length_character(static_cast<unsigned char>(letter), unit) || (separator && separated)) continue;
        separated = separated || separator;
        kept += letter;
    }
    std::string number = kept;
    std::ranges::replace(number, ',', '.');
    double value = 0.0;
    const std::from_chars_result parsed =
        std::from_chars(number.data(), number.data() + number.size(), value, std::chars_format::fixed);
    const bool too_large = parsed.ec == std::errc::result_out_of_range ||
                           (parsed.ec == std::errc{} && std::round(value * pixels_per(unit)) > limit);
    return too_large ? format_length(limit, unit) : kept;
}

}  // namespace lsp
