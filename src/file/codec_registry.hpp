#pragma once

#include <filesystem>
#include <span>
#include <string_view>
#include <vector>

#include "file/codec.hpp"
#include "util/registry.hpp"

namespace lsp {

// The formats pictures can be read and written in.
class CodecRegistry {
public:
    using Providers = ProviderRegistry<const Codec*>;

    explicit CodecRegistry(std::vector<Providers::Entry> entries);

    // The formats this program ships with.
    [[nodiscard]] static const CodecRegistry& standard();

    // The codec whose extension the path has, whatever the case.
    [[nodiscard]] const Codec* for_path(const std::filesystem::path& path) const;
    // The same, but only a codec that can write.
    [[nodiscard]] const Codec* writer_for_path(const std::filesystem::path& path) const;
    // The first codec that recognizes the bytes.
    [[nodiscard]] const Codec* recognize(std::span<const std::uint8_t> bytes) const;
    [[nodiscard]] Result<PixelBuffer> decode(std::span<const std::uint8_t> bytes) const;

    // The extensions of every file that can be read.
    [[nodiscard]] std::vector<std::string_view> readable_extensions() const;
    // The codecs that can write, in the order the save dialog lists them.
    [[nodiscard]] std::vector<const Codec*> writers() const;
    // The format new files are saved in.
    [[nodiscard]] const Codec& default_writer() const;

private:
    Providers m_providers;
};

}  // namespace lsp
