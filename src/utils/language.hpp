#pragma once

#include <string>
#include <string_view>

namespace lsp {

// The translation of the interface that suits a locale name such as
// "zh_TW.UTF-8", "fr-CA" or "ja", or empty when the program has none for it.
[[nodiscard]] std::string translation_for_locale(std::string_view locale);

// The translation that suits the language the system is set to.
[[nodiscard]] std::string system_translation();

}  // namespace lsp
