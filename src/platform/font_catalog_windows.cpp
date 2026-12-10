#include "platform/font_catalog.hpp"

#include <algorithm>
#include <cstddef>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <dwrite.h>

namespace lsp {
namespace {

// Holds one COM reference for the lifetime of the value.
template <typename Interface>
class ComRef {
public:
    ComRef() = default;
    ComRef(const ComRef&) = delete;
    ComRef& operator=(const ComRef&) = delete;
    ~ComRef() {
        if (m_pointer != nullptr) m_pointer->Release();
    }

    [[nodiscard]] Interface* operator->() const noexcept { return m_pointer; }
    [[nodiscard]] Interface* get() const noexcept { return m_pointer; }
    [[nodiscard]] Interface** put() noexcept { return &m_pointer; }

private:
    Interface* m_pointer = nullptr;
};

std::string utf8_from_wide(std::wstring_view text) {
    if (text.empty()) return {};
    const int length = static_cast<int>(text.size());
    const int size =
        ::WideCharToMultiByte(CP_UTF8, 0, text.data(), length, nullptr, 0, nullptr, nullptr);
    if (size <= 0) return {};
    std::string result(static_cast<std::size_t>(size), '\0');
    ::WideCharToMultiByte(CP_UTF8, 0, text.data(), length, result.data(), size, nullptr, nullptr);
    return result;
}

std::wstring wide_from_utf8(std::string_view text) {
    if (text.empty()) return {};
    const int length = static_cast<int>(text.size());
    const int size = ::MultiByteToWideChar(CP_UTF8, 0, text.data(), length, nullptr, 0);
    if (size <= 0) return {};
    std::wstring result(static_cast<std::size_t>(size), L'\0');
    ::MultiByteToWideChar(CP_UTF8, 0, text.data(), length, result.data(), size);
    return result;
}

// The name DirectWrite shows for a family, in English when it offers one.
std::wstring family_name(IDWriteLocalizedStrings* names) {
    UINT32 index = 0;
    BOOL found = FALSE;
    if (names->FindLocaleName(L"en-us", &index, &found) != S_OK || found == FALSE) index = 0;
    UINT32 length = 0;
    if (names->GetStringLength(index, &length) != S_OK) return {};
    std::wstring name(static_cast<std::size_t>(length) + 1, L'\0');
    if (names->GetString(index, name.data(), length + 1) != S_OK) return {};
    name.resize(length);
    return name;
}

// The file that holds a font, empty when the platform does not let the file be
// located.
std::string font_file(IDWriteFont* font) {
    ComRef<IDWriteFontFace> face;
    if (font->CreateFontFace(face.put()) != S_OK) return {};

    UINT32 count = 0;
    if (face->GetFiles(&count, nullptr) != S_OK || count == 0) return {};
    std::vector<IDWriteFontFile*> files(count, nullptr);
    if (face->GetFiles(&count, files.data()) != S_OK) {
        for (IDWriteFontFile* file : files) {
            if (file != nullptr) file->Release();
        }
        return {};
    }

    std::string path;
    for (IDWriteFontFile* file : files) {
        if (file == nullptr) continue;
        const void* key = nullptr;
        UINT32 key_size = 0;
        if (file->GetReferenceKey(&key, &key_size) != S_OK) continue;
        ComRef<IDWriteFontFileLoader> loader;
        if (file->GetLoader(loader.put()) != S_OK) continue;
        ComRef<IDWriteLocalFontFileLoader> local;
        if (loader->QueryInterface(__uuidof(IDWriteLocalFontFileLoader),
                                   reinterpret_cast<void**>(local.put())) != S_OK) {
            continue;
        }
        UINT32 length = 0;
        if (local->GetFilePathLengthFromKey(key, key_size, &length) != S_OK) continue;
        std::wstring wide(static_cast<std::size_t>(length) + 1, L'\0');
        if (local->GetFilePathFromKey(key, key_size, wide.data(), length + 1) != S_OK) continue;
        wide.resize(length);
        path = utf8_from_wide(wide);
        if (!path.empty()) break;
    }
    for (IDWriteFontFile* file : files) {
        if (file != nullptr) file->Release();
    }
    return path;
}

// The regular face of a family, which the text tool thickens and slants itself.
// The family's first font is not always that one: it can be a light or condensed
// cut.
bool regular_font(IDWriteFontFamily* family, ComRef<IDWriteFont>& font) {
    return family->GetFirstMatchingFont(DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                        DWRITE_FONT_STYLE_NORMAL, font.put()) == S_OK;
}

// Every family DirectWrite reports, with the file of its regular face. The
// names DirectWrite returns are already unique, so no two entries share a
// family.
std::vector<FontFace> load_faces(IDWriteFontCollection* collection) {
    std::vector<FontFace> faces;
    if (collection == nullptr) return faces;
    const UINT32 family_count = collection->GetFontFamilyCount();
    for (UINT32 index = 0; index < family_count; ++index) {
        ComRef<IDWriteFontFamily> family;
        if (collection->GetFontFamily(index, family.put()) != S_OK) continue;
        ComRef<IDWriteLocalizedStrings> names;
        if (family->GetFamilyNames(names.put()) != S_OK) continue;
        const std::string name = utf8_from_wide(family_name(names.get()));
        if (name.empty()) continue;

        ComRef<IDWriteFont> font;
        if (!regular_font(family.get(), font)) continue;
        faces.push_back({name, font_file(font.get())});
    }

    sort_faces(faces);
    return faces;
}

class DirectWriteCatalog final : public FontCatalog {
public:
    DirectWriteCatalog() = default;

    [[nodiscard]] std::vector<FontFace> faces() const override {
        std::call_once(m_faces_once, [this] { m_faces = load_faces(collection()); });
        return m_faces;
    }

    [[nodiscard]] std::string face_path(std::string_view family) const override {
        IDWriteFontCollection* fonts = collection();
        if (fonts == nullptr) return {};
        const std::wstring wide = wide_from_utf8(family);
        if (wide.empty()) return {};
        UINT32 index = 0;
        BOOL exists = FALSE;
        if (fonts->FindFamilyName(wide.c_str(), &index, &exists) != S_OK || exists == FALSE) return {};
        ComRef<IDWriteFontFamily> font_family;
        if (fonts->GetFontFamily(index, font_family.put()) != S_OK) return {};
        ComRef<IDWriteFont> font;
        if (!regular_font(font_family.get(), font)) return {};
        return font_file(font.get());
    }

    [[nodiscard]] std::string face_path_covering(char32_t codepoint) const override {
        IDWriteFontCollection* fonts = collection();
        if (fonts == nullptr) return {};
        const UINT32 family_count = fonts->GetFontFamilyCount();
        for (UINT32 index = 0; index < family_count; ++index) {
            ComRef<IDWriteFontFamily> family;
            if (fonts->GetFontFamily(index, family.put()) != S_OK) continue;
            ComRef<IDWriteFont> font;
            if (!regular_font(family.get(), font)) continue;
            BOOL has_glyph = FALSE;
            if (font->HasCharacter(static_cast<UINT32>(codepoint), &has_glyph) != S_OK ||
                has_glyph == FALSE) {
                continue;
            }
            std::string path = font_file(font.get());
            if (!path.empty()) return path;
        }
        return {};
    }

private:
    [[nodiscard]] IDWriteFontCollection* collection() const {
        std::call_once(m_collection_once, [this] {
            ComRef<IDWriteFactory> factory;
            if (DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                    reinterpret_cast<IUnknown**>(factory.put())) != S_OK) {
                return;
            }
            (void)factory->GetSystemFontCollection(m_collection.put());
        });
        return m_collection.get();
    }

    mutable std::once_flag m_collection_once;
    mutable ComRef<IDWriteFontCollection> m_collection;
    mutable std::once_flag m_faces_once;
    mutable std::vector<FontFace> m_faces;
};

}  // namespace

const FontCatalog& installed_fonts() {
    static const DirectWriteCatalog catalog;
    return catalog;
}

}  // namespace lsp
