#pragma once

#include <string>
#include <string_view>

namespace lsp {

// The translation of the interface that suits a locale name such as
// "zh_TW.UTF-8", "fr-CA" or "ja", or empty when the program has none for it.
[[nodiscard]] std::string translation_for_locale(std::string_view locale);

inline constexpr const char* kLanguageOverrideVariable = "LS_PAINT_LANG";

// The translation that suits the system's language, or the one named by
// LS_PAINT_LANG, which takes precedence.
[[nodiscard]] std::string system_translation();

[[nodiscard]] bool is_rtl_language(std::string_view language) noexcept;

}  // namespace lsp
