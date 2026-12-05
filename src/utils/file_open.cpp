#include "utils/file_open.hpp"

#include <memory>

namespace lsp {

namespace {

struct FileCloser {
    void operator()(std::FILE* file) const { std::fclose(file); }
};

}  // namespace

std::FILE* open_file(const std::filesystem::path& path, FileMode mode) {
#ifdef _WIN32
    return _wfopen(path.c_str(), mode == FileMode::Read ? L"rb" : L"wb");
#else
    return std::fopen(path.c_str(), mode == FileMode::Read ? "rb" : "wb");
#endif
}

std::optional<std::vector<std::uint8_t>> read_file(const std::filesystem::path& path) {
    const std::unique_ptr<std::FILE, FileCloser> file(open_file(path, FileMode::Read));
    if (!file) return std::nullopt;
    std::vector<std::uint8_t> bytes;
    std::uint8_t chunk[1 << 16];
    for (std::size_t count; (count = std::fread(chunk, 1, sizeof(chunk), file.get())) > 0;)
        bytes.insert(bytes.end(), chunk, chunk + count);
    if (std::ferror(file.get())) return std::nullopt;
    return bytes;
}

}  // namespace lsp
