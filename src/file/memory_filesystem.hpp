#pragma once

#include <map>
#include <set>

#include "file/filesystem.hpp"
#include "platform/path_text.hpp"

namespace lsp {

// Files kept in memory, for tests. Writes and opens can be made to fail.
class MemoryFileSystem final : public FileSystem {
public:
    void add_directory(const std::filesystem::path& path) { m_directories.insert(path.generic_string()); }
    void add_file(const std::filesystem::path& path, std::vector<std::uint8_t> bytes) {
        m_files[path.generic_string()] = std::move(bytes);
    }
    // The next write, and every one after it, fails.
    void fail_writes(bool fail = true) { m_fail_writes = fail; }
    void fail_reads(bool fail = true) { m_fail_reads = fail; }

    [[nodiscard]] bool is_regular_file(const std::filesystem::path& path) const override {
        return m_files.contains(path.generic_string());
    }
    [[nodiscard]] bool is_directory(const std::filesystem::path& path) const override {
        return m_directories.contains(path.generic_string());
    }
    [[nodiscard]] Result<std::vector<std::uint8_t>> read_file(const std::filesystem::path& path) const override {
        const auto found = m_files.find(path.generic_string());
        if (found == m_files.end() || m_fail_reads) return fail(ErrorCode::IoFailed, "Cannot open: " + utf8_from_path(path));
        return found->second;
    }
    [[nodiscard]] Result<void> write_file(const std::filesystem::path& path,
                                          std::span<const std::uint8_t> bytes) override {
        if (m_fail_writes) return fail(ErrorCode::IoFailed, "Failed to write " + utf8_from_path(path));
        m_files[path.generic_string()].assign(bytes.begin(), bytes.end());
        return {};
    }

    [[nodiscard]] const std::vector<std::uint8_t>* file(const std::filesystem::path& path) const {
        const auto found = m_files.find(path.generic_string());
        return found == m_files.end() ? nullptr : &found->second;
    }

private:
    std::map<std::string, std::vector<std::uint8_t>> m_files;
    std::set<std::string> m_directories;
    bool m_fail_writes = false;
    bool m_fail_reads = false;
};

}  // namespace lsp
