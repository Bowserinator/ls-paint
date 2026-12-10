#pragma once

#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "util/strings.hpp"

namespace lsp {

// Encode a list into a single stored value. Items are joined with '|' and each
// one is wrapped in '"'; '\', '|' and '"' inside an item are escaped with a
// backslash. The quotes are what tell a list of one empty item from an empty
// list, which would otherwise both encode to nothing.
[[nodiscard]] inline std::string encode_list(const std::vector<std::string>& items) {
    std::string out;
    for (std::size_t i = 0; i < items.size(); ++i) {
        if (i != 0) out.push_back('|');
        out.push_back('"');
        for (char c : items[i]) {
            if (c == '\\' || c == '|' || c == '"') out.push_back('\\');
            out.push_back(c);
        }
        out.push_back('"');
    }
    return out;
}

// Drops the wrapping quotes encode_list writes. Values written before the
// quotes existed came bare and are returned as they are.
[[nodiscard]] inline std::string unwrap_list_item(std::string item) {
    if (item.size() >= 2 && item.front() == '"' && item.back() == '"') return item.substr(1, item.size() - 2);
    return item;
}

[[nodiscard]] inline std::vector<std::string> decode_list(std::string_view encoded) {
    std::vector<std::string> items;
    if (encoded.empty()) return items;
    std::string current;
    for (std::size_t i = 0; i < encoded.size(); ++i) {
        if (encoded[i] == '\\' && i + 1 < encoded.size()) {
            current.push_back(encoded[++i]);
            continue;
        }
        if (encoded[i] == '|') {
            items.push_back(unwrap_list_item(std::move(current)));
            current.clear();
            continue;
        }
        current.push_back(encoded[i]);
    }
    items.push_back(unwrap_list_item(std::move(current)));
    return items;
}

// How each kind of setting is written as text and read back.
template <typename T>
struct SettingCodec;

template <>
struct SettingCodec<int> {
    static std::string encode(int value) { return std::to_string(value); }
    // Nothing when the text is not a whole number.
    static std::optional<int> decode(std::string_view text) { return parse_int(text); }
};

// A flag: a value of zero is false and everything else is true.
template <>
struct SettingCodec<bool> {
    static std::string encode(bool value) { return value ? "1" : "0"; }
    static std::optional<bool> decode(std::string_view text) {
        const std::optional<int> value = parse_int(text);
        return value ? std::optional<bool>(*value != 0) : std::nullopt;
    }
};

template <>
struct SettingCodec<std::string> {
    static std::string encode(const std::string& value) { return value; }
    static std::optional<std::string> decode(std::string_view text) { return std::string(text); }
};

template <>
struct SettingCodec<std::vector<std::string>> {
    static std::string encode(const std::vector<std::string>& value) { return encode_list(value); }
    static std::optional<std::vector<std::string>> decode(std::string_view text) { return decode_list(text); }
};

}  // namespace lsp
