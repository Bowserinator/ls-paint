#pragma once

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>

namespace lsp {

[[nodiscard]] inline char to_lower(char letter) {
    return static_cast<char>(std::tolower(static_cast<unsigned char>(letter)));
}

[[nodiscard]] inline char to_upper(char letter) {
    return static_cast<char>(std::toupper(static_cast<unsigned char>(letter)));
}

[[nodiscard]] inline std::string lowered(std::string_view text) {
    std::string result(text);
    std::ranges::transform(result, result.begin(), [](char letter) { return to_lower(letter); });
    return result;
}

[[nodiscard]] inline std::string uppered(std::string_view text) {
    std::string result(text);
    std::ranges::transform(result, result.begin(), [](char letter) { return to_upper(letter); });
    return result;
}

[[nodiscard]] inline bool equals_ignore_case(std::string_view left, std::string_view right) {
    return std::ranges::equal(left, right, {}, to_lower, to_lower);
}

[[nodiscard]] inline std::string_view trimmed(std::string_view text) {
    const auto is_space = [](char letter) {
        return std::isspace(static_cast<unsigned char>(letter)) != 0;
    };
    while (!text.empty() && is_space(text.front())) text.remove_prefix(1);
    while (!text.empty() && is_space(text.back())) text.remove_suffix(1);
    return text;
}

// The whole of `text` read as a decimal, or nothing when any of it is not part
// of the number or the number does not fit.
[[nodiscard]] inline std::optional<int> parse_int(std::string_view text) {
    int value = 0;
    const char* end = text.data() + text.size();
    const std::from_chars_result parsed = std::from_chars(text.data(), end, value);
    if (text.empty() || parsed.ec != std::errc{} || parsed.ptr != end) return std::nullopt;
    return value;
}


// The value of a hexadecimal digit, which must be one.
[[nodiscard]] inline int hex_digit_value(char digit) {
    if (digit >= '0' && digit <= '9') return digit - '0';
    if (digit >= 'a' && digit <= 'f') return digit - 'a' + 10;
    return digit - 'A' + 10;
}

// Steps past one UTF-8 sequence of `text` at `index` and returns its codepoint.
// Malformed bytes decode as the replacement character.
[[nodiscard]] inline std::uint32_t next_codepoint(std::string_view text, std::size_t& index) {
    const auto lead = static_cast<unsigned char>(text[index++]);
    if (lead < 0x80) return lead;

    int continuation = 0;
    std::uint32_t codepoint = 0;
    if ((lead & 0xE0) == 0xC0) {
        continuation = 1;
        codepoint = lead & 0x1F;
    } else if ((lead & 0xF0) == 0xE0) {
        continuation = 2;
        codepoint = lead & 0x0F;
    } else if ((lead & 0xF8) == 0xF0) {
        continuation = 3;
        codepoint = lead & 0x07;
    } else {
        return 0xFFFD;
    }
    if (index + static_cast<std::size_t>(continuation) > text.size()) {
        index = text.size();
        return 0xFFFD;
    }
    for (int i = 0; i < continuation; ++i) {
        const auto byte = static_cast<unsigned char>(text[index]);
        if ((byte & 0xC0) != 0x80) return 0xFFFD;
        codepoint = (codepoint << 6) | (byte & 0x3F);
        ++index;
    }
    return codepoint;
}

}  // namespace lsp
