#include "file/codec_registry.hpp"

#include <algorithm>
#include <utility>

#include "file/codecs/builtin.hpp"
#include "platform/path_text.hpp"
#include "util/strings.hpp"

namespace lsp {

namespace {

// Enough to tell every format apart.
constexpr std::size_t kSniffSize = 16;

}  // namespace

CodecRegistry::CodecRegistry(std::vector<Providers::Entry> entries) : m_providers(std::move(entries)) {}

const CodecRegistry& CodecRegistry::standard() {
    static const CodecRegistry registry({
        {"webp", 30, &webp_codec()},
        {"jxl", 30, &jxl_codec()},
        {"png", 20, &png_codec()},
        {"bmp", 20, &bmp_codec()},
        {"jpeg", 20, &jpeg_codec()},
        {"other", 0, &other_image_codec()},
    });
    return registry;
}

const Codec* CodecRegistry::for_path(const std::filesystem::path& path) const {
    const std::string extension = lowered(utf8_from_path(path.extension()));
    for (const Providers::Entry* entry : m_providers.by_preference()) {
        const std::span<const std::string_view> extensions = entry->provider->extensions();
        if (std::ranges::find(extensions, extension) != extensions.end()) return entry->provider;
    }
    return nullptr;
}

const Codec* CodecRegistry::writer_for_path(const std::filesystem::path& path) const {
    const Codec* codec = for_path(path);
    return codec != nullptr && codec->can_encode() ? codec : nullptr;
}

const Codec* CodecRegistry::recognize(std::span<const std::uint8_t> bytes) const {
    const std::span<const std::uint8_t> head = bytes.first(std::min(bytes.size(), kSniffSize));
    for (const Providers::Entry* entry : m_providers.by_preference())
        if (entry->provider->recognizes(head)) return entry->provider;
    return nullptr;
}

Result<PixelBuffer> CodecRegistry::decode(std::span<const std::uint8_t> bytes) const {
    const Codec* codec = recognize(bytes);
    if (codec == nullptr) return fail(ErrorCode::Unsupported, "Cannot decode image: unknown format");
    return codec->decode(bytes);
}

std::vector<std::string_view> CodecRegistry::readable_extensions() const {
    std::vector<std::string_view> all;
    for (const Providers::Entry* entry : m_providers.by_preference()) {
        const std::span<const std::string_view> extensions = entry->provider->extensions();
        all.insert(all.end(), extensions.begin(), extensions.end());
    }
    return all;
}

std::vector<const Codec*> CodecRegistry::writers() const {
    std::vector<const Codec*> writers;
    for (const Providers::Entry* entry : m_providers.by_preference())
        if (entry->provider->can_encode()) writers.push_back(entry->provider);
    return writers;
}

const Codec& CodecRegistry::default_writer() const {
    return *writers().front();
}

}  // namespace lsp
