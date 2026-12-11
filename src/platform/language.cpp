#include "platform/language.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <vector>

#include "platform/env.hpp"
#include "util/strings.hpp"

#ifdef _WIN32
#include <windows.h>
#endif

namespace lsp {

namespace {

// Splits "zh_TW.UTF-8@euro" or "zh-Hant-TW" into its lowercase words.
std::vector<std::string> locale_words(std::string_view locale) {
    const std::size_t end = locale.find_first_of(".@");
    if (end != std::string_view::npos) locale = locale.substr(0, end);
    std::vector<std::string> words;
    std::string word;
    for (const char c : locale) {
        if (c == '_' || c == '-') {
            if (!word.empty()) words.push_back(lowered(word));
            word.clear();
        } else {
            word += c;
        }
    }
    if (!word.empty()) words.push_back(lowered(word));
    return words;
}

bool has_word(const std::vector<std::string>& words, std::string_view wanted) {
    return std::ranges::find(words, wanted) != words.end();
}

}  // namespace

std::string translation_for_locale(std::string_view locale) {
    const std::vector<std::string> words = locale_words(locale);
    if (words.empty()) return {};
    const std::string& language = words.front();
    if (language == "es" || language == "fr" || language == "ru" || language == "ko") return language;
    if (language == "ja") return "ja";
    // "iw" is the code older systems still use for Hebrew.
    if (language == "he" || language == "iw") return "he";
    if (language == "zh") {
        // Traditional characters are written in Taiwan, Hong Kong and Macao.
        const bool traditional =
            has_word(words, "hant") || has_word(words, "tw") || has_word(words, "hk") || has_word(words, "mo");
        return traditional && !has_word(words, "hans") ? "zh_TW" : "zh_CN";
    }
    return {};
}

std::string system_translation() {
    // A value with no translation (such as "en") gives English.
    if (const auto forced = env_value(kLanguageOverrideVariable)) return translation_for_locale(*forced);
#ifdef _WIN32
    wchar_t name[LOCALE_NAME_MAX_LENGTH] = {};
    if (GetUserDefaultLocaleName(name, LOCALE_NAME_MAX_LENGTH) <= 0) return {};
    std::string narrow;
    for (const wchar_t* c = name; *c != L'\0'; ++c) narrow += *c < 128 ? static_cast<char>(*c) : '_';
    return translation_for_locale(narrow);
#else
    // LANGUAGE is a list in order of preference and beats the rest, which are
    // looked at in the order the C library does.
    if (const auto list = env_value("LANGUAGE")) {
        std::size_t start = 0;
        while (start <= list->size()) {
            std::size_t colon = list->find(':', start);
            if (colon == std::string::npos) colon = list->size();
            const std::string item = list->substr(start, colon - start);
            if (item == "C" || item == "POSIX") return {};
            if (const std::string found = translation_for_locale(item); !found.empty()) return found;
            start = colon + 1;
        }
    }
    for (const char* name : std::array{"LC_ALL", "LC_MESSAGES", "LANG"}) {
        if (const auto value = env_value(name)) {
            if (*value == "C" || *value == "POSIX") return {};
            return translation_for_locale(*value);
        }
    }
    return {};
#endif
}

bool is_rtl_language(std::string_view language) noexcept {
    return language == "he";
}

}  // namespace lsp
