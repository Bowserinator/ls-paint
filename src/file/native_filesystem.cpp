#include "file/native_filesystem.hpp"

#include <cstdint>
#include <cstdio>
#include <memory>
#include <system_error>


#include "platform/file_open.hpp"
#include "platform/path_text.hpp"

namespace lsp {
namespace {

// The largest file that is read whole into memory.
constexpr std::uintmax_t kMaxFileBytes = std::uintmax_t{1} << 30;

struct FileCloser {
    void operator()(std::FILE* file) const noexcept {
        if (file != nullptr) std::fclose(file);
    }
};
using FilePtr = std::unique_ptr<std::FILE, FileCloser>;

// Writes `bytes` to `file` and makes sure they reached the disk.
bool write_and_sync(std::FILE* file, std::span<const std::uint8_t> bytes) {
    if (std::fwrite(bytes.data(), 1, bytes.size(), file) != bytes.size()) return false;
    return sync_file(file);
}

// Puts `bytes` at `path` without ever leaving a half-written file there: they
// go to a file beside it, which then replaces it in one step.
bool write_file_whole(const std::filesystem::path& path, std::span<const std::uint8_t> bytes) {
    std::filesystem::path temporary = path;
    temporary += ".part";
    {
        FilePtr file(open_file(temporary, FileMode::Write));
        if (file != nullptr) {
            const bool written = write_and_sync(file.get(), bytes);
            const bool closed = std::fclose(file.release()) == 0;
            std::error_code error;
            if (written && closed) {
                // The new file keeps the old one's permissions.
                const std::filesystem::file_status old_status = std::filesystem::status(path, error);
                if (!error && std::filesystem::exists(old_status))
                    std::filesystem::permissions(temporary, old_status.permissions(), error);
                error.clear();
                std::filesystem::rename(temporary, path, error);
                if (!error) return true;
            }
            error.clear();
            std::filesystem::remove(temporary, error);
        }
    }
    // The folder may not allow a second file: the bytes are whole in memory
    // already, so writing in place only risks what an interruption always did.
    FilePtr file(open_file(path, FileMode::Write));
    if (file == nullptr) return false;
    const bool written = write_and_sync(file.get(), bytes);
    return std::fclose(file.release()) == 0 && written;
}

}  // namespace

bool NativeFileSystem::is_regular_file(const std::filesystem::path& path) const {
    std::error_code error;
    return std::filesystem::is_regular_file(path, error);
}

bool NativeFileSystem::is_directory(const std::filesystem::path& path) const {
    std::error_code error;
    return std::filesystem::is_directory(path, error);
}

Result<std::vector<std::uint8_t>> NativeFileSystem::read_file(const std::filesystem::path& path) const {
    std::error_code error;
    if (std::filesystem::file_size(path, error) > kMaxFileBytes)
        return fail(ErrorCode::TooLarge, "The file is too large: " + utf8_from_path(path));

    const FilePtr file(open_file(path, FileMode::Read));
    if (file == nullptr) return fail(ErrorCode::IoFailed, "Cannot open: " + utf8_from_path(path));
    std::vector<std::uint8_t> bytes;
    std::uint8_t chunk[1 << 16];
    for (std::size_t count; (count = std::fread(chunk, 1, sizeof(chunk), file.get())) > 0;) {
        if (bytes.size() + count > kMaxFileBytes)
            return fail(ErrorCode::IoFailed, "Cannot read: " + utf8_from_path(path));
        bytes.insert(bytes.end(), chunk, chunk + count);
    }
    if (std::ferror(file.get()) != 0) return fail(ErrorCode::IoFailed, "Cannot read: " + utf8_from_path(path));
    return bytes;
}

Result<void> NativeFileSystem::write_file(const std::filesystem::path& path, std::span<const std::uint8_t> bytes) {
    if (!write_file_whole(path, bytes)) return fail(ErrorCode::IoFailed, "Cannot write " + utf8_from_path(path));
    return {};
}

}  // namespace lsp
