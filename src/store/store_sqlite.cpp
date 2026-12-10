#include "store/store_sqlite.hpp"

#include <chrono>
#include <cstdio>
#include <fstream>
#include <sqlite3.h>
#include <system_error>

#include "platform/path_text.hpp"
#include "util/diag/log.hpp"

namespace lsp {

namespace {

constexpr int kBusyTimeoutMs = 2000;

// Whether `code` says the file itself is damaged, not merely unavailable.
bool means_corruption(int code) { return (code & 0xFF) == SQLITE_CORRUPT || (code & 0xFF) == SQLITE_NOTADB; }

constexpr const char* kCreateTableSql =
    "CREATE TABLE IF NOT EXISTS kv ("
    "  key   TEXT PRIMARY KEY,"
    "  value TEXT NOT NULL"
    ");";

// SQLite names a database's write-ahead log and its shared-memory file after
// the database itself. Moving a corrupted database without them leaves a stale
// pair beside the fresh file, which a later open may replay or reject.
void move_wal_sidecars(const std::filesystem::path& from, const std::filesystem::path& to) {
    for (const char* suffix : {"-wal", "-shm"}) {
        std::filesystem::path source = from;
        source += suffix;
        std::filesystem::path destination = to;
        destination += suffix;
        std::error_code error;
        if (!std::filesystem::exists(source, error)) continue;
        std::filesystem::rename(source, destination, error);
        if (!error) continue;
        std::filesystem::remove(source, error);
    }
}

}  // namespace

SQLiteStore::SQLiteStore(std::filesystem::path path) : m_path(std::move(path)) {
    open_db();
    load();
}

SQLiteStore::~SQLiteStore() {
    if (m_db) close_db();
    clear_active();
}

std::filesystem::path SQLiteStore::marker_path() const {
    auto path = m_path;
    path += ".active";
    return path;
}

void SQLiteStore::mark_active() const {
    std::ofstream marker(marker_path(), std::ios::trunc);
}

void SQLiteStore::clear_active() const {
    std::error_code error;
    std::filesystem::remove(marker_path(), error);
}

void SQLiteStore::close_db() {
    sqlite3_close(m_db);
    m_db = nullptr;
}

bool SQLiteStore::connect() {
    if (sqlite3_open(utf8_from_path(m_path).c_str(), &m_db) != SQLITE_OK) {
        LSP_LOG_ERROR("SQLiteStore: failed to open '%s': %s", utf8_from_path(m_path).c_str(),
                     m_db ? sqlite3_errmsg(m_db) : "unknown error");
        if (m_db) close_db();
        return false;
    }
    // A write-ahead log keeps a crash mid-save from corrupting committed data,
    // and settings do not need to survive a power loss.
    // Another instance may hold the file for a moment.
    sqlite3_busy_timeout(m_db, kBusyTimeoutMs);
    sqlite3_exec(m_db, "PRAGMA journal_mode=WAL;", nullptr, nullptr, nullptr);
    sqlite3_exec(m_db, "PRAGMA synchronous=NORMAL;", nullptr, nullptr, nullptr);
    return true;
}

bool SQLiteStore::create_table() {
    char* error = nullptr;
    const int rc = sqlite3_exec(m_db, kCreateTableSql, nullptr, nullptr, &error);
    if (rc == SQLITE_OK) return true;
    LSP_LOG_ERROR("SQLiteStore: failed to create table: %s", error ? error : "unknown error");
    sqlite3_free(error);
    close_db();
    if (means_corruption(rc) && !m_recovered) recover_from_corruption();
    return m_db != nullptr;
}

void SQLiteStore::open_db() {
    std::error_code error;
    const auto parent = m_path.parent_path();
    if (!parent.empty()) std::filesystem::create_directories(parent, error);

    const bool had_db = std::filesystem::exists(m_path, error);
    const bool crashed_last_run = had_db && std::filesystem::exists(marker_path(), error);
    if (!connect()) return;

    if (crashed_last_run && database_is_corrupt()) {
        LSP_LOG_ERROR("SQLiteStore: '%s' failed integrity check", utf8_from_path(m_path).c_str());
        close_db();
        recover_from_corruption();
        if (m_db) mark_active();
        return;
    }
    if (create_table() && m_db) mark_active();
}

void SQLiteStore::recover_from_corruption() {
    std::error_code error;
    const auto stamp = std::chrono::duration_cast<std::chrono::seconds>(
                           std::chrono::system_clock::now().time_since_epoch())
                           .count();
    auto backup_path = m_path;
    backup_path += ".corrupt-" + std::to_string(stamp);

    std::filesystem::rename(m_path, backup_path, error);
    if (error) {
        // Without the file moved aside there is nothing safe to replace it
        // with, so the store stays in memory only.
        LSP_LOG_ERROR("SQLiteStore: could not move aside corrupted '%s': %s",
                     utf8_from_path(m_path).c_str(), error.message().c_str());
        return;
    }
    LSP_LOG_INFO("SQLiteStore: backed up corrupted '%s' to '%s', starting fresh",
                 utf8_from_path(m_path).c_str(), utf8_from_path(backup_path).c_str());

    move_wal_sidecars(m_path, backup_path);

    if (!connect() || !create_table()) return;

    m_data.clear();
    m_persisted.clear();
    m_recovered = true;
    m_backup_path = std::move(backup_path);
}

bool SQLiteStore::database_is_corrupt() const {
    sqlite3_stmt* stmt = nullptr;
    const int prepared = sqlite3_prepare_v2(m_db, "PRAGMA quick_check(1);", -1, &stmt, nullptr);
    if (prepared != SQLITE_OK) return means_corruption(prepared);

    bool corrupt = false;
    const int stepped = sqlite3_step(stmt);
    if (stepped == SQLITE_ROW) {
        const auto* text = reinterpret_cast<const char*>(sqlite3_column_text(stmt, 0));
        corrupt = !text || std::string_view(text) != "ok";
    } else if (stepped != SQLITE_DONE) {
        corrupt = means_corruption(stepped);
    }
    sqlite3_finalize(stmt);
    return corrupt;
}

std::optional<std::string> SQLiteStore::get(std::string_view key) const {
    auto it = m_data.find(std::string(key));
    if (it == m_data.end()) return std::nullopt;
    return it->second;
}

void SQLiteStore::set(std::string_view key, std::string_view value) {
    m_data[std::string(key)] = std::string(value);
}

bool SQLiteStore::erase(std::string_view key) { return m_data.erase(std::string(key)) > 0; }

void SQLiteStore::load() {
    if (!m_db) return;

    sqlite3_stmt* stmt = nullptr;
    const int prepared = sqlite3_prepare_v2(m_db, "SELECT key, value FROM kv;", -1, &stmt, nullptr);
    if (prepared != SQLITE_OK) {
        const int code = sqlite3_errcode(m_db);
        LSP_LOG_ERROR("SQLiteStore: failed to prepare select: %s", sqlite3_errmsg(m_db));
        if (means_corruption(code) && !m_recovered) {
            close_db();
            recover_from_corruption();
            if (m_db) load();
        }
        return;
    }

    // Read into a local map and only adopt it once the whole table is in:
    // save() writes the cache back, so a half-read cache would drop the rest.
    std::map<std::string, std::string> loaded;
    int step_result = SQLITE_DONE;
    while ((step_result = sqlite3_step(stmt)) == SQLITE_ROW) {
        const auto* key_text = reinterpret_cast<const char*>(sqlite3_column_text(stmt, 0));
        const auto* value_text = reinterpret_cast<const char*>(sqlite3_column_text(stmt, 1));
        if (!key_text) continue;
        loaded[std::string(key_text)] = value_text ? std::string(value_text) : std::string();
    }

    sqlite3_finalize(stmt);
    if (step_result != SQLITE_DONE) {
        LSP_LOG_ERROR("SQLiteStore: failed to read every row: %s", sqlite3_errmsg(m_db));
        if (means_corruption(step_result) && !m_recovered) {
            close_db();
            recover_from_corruption();
            if (m_db) load();
        }
        return;
    }
    m_data = loaded;
    m_persisted = std::move(loaded);
    m_loaded = true;
}

void SQLiteStore::save() const {
    if (!m_db || !m_loaded) return;
    if (m_data == m_persisted) return;

    char* err = nullptr;
    if (sqlite3_exec(m_db, "BEGIN IMMEDIATE TRANSACTION;", nullptr, nullptr, &err) != SQLITE_OK) {
        LSP_LOG_ERROR("SQLiteStore: failed to begin transaction: %s",
                     err ? err : "unknown error");
        sqlite3_free(err);
        return;
    }

    bool ok = true;
    sqlite3_stmt* delete_stmt = nullptr;
    for (const auto& [key, value] : m_persisted) {
        (void)value;
        if (m_data.contains(key)) continue;
        if (!delete_stmt &&
            sqlite3_prepare_v2(m_db, "DELETE FROM kv WHERE key = ?;", -1, &delete_stmt, nullptr) != SQLITE_OK) {
            LSP_LOG_ERROR("SQLiteStore: failed to prepare delete: %s", sqlite3_errmsg(m_db));
            ok = false;
            break;
        }
        sqlite3_reset(delete_stmt);
        sqlite3_bind_text(delete_stmt, 1, key.data(), static_cast<int>(key.size()), SQLITE_TRANSIENT);
        if (sqlite3_step(delete_stmt) != SQLITE_DONE) {
            LSP_LOG_ERROR("SQLiteStore: failed to delete key '%s': %s", key.c_str(), sqlite3_errmsg(m_db));
            ok = false;
            break;
        }
    }
    if (delete_stmt) sqlite3_finalize(delete_stmt);

    sqlite3_stmt* upsert_stmt = nullptr;
    for (const auto& [key, value] : m_data) {
        if (!ok) break;
        const auto prev = m_persisted.find(key);
        if (prev != m_persisted.end() && prev->second == value) continue;
        if (!upsert_stmt &&
            sqlite3_prepare_v2(m_db,
                               "INSERT INTO kv (key, value) VALUES (?, ?) "
                               "ON CONFLICT(key) DO UPDATE SET value = excluded.value;",
                               -1, &upsert_stmt, nullptr) != SQLITE_OK) {
            LSP_LOG_ERROR("SQLiteStore: failed to prepare upsert: %s", sqlite3_errmsg(m_db));
            ok = false;
            break;
        }
        sqlite3_reset(upsert_stmt);
        sqlite3_bind_text(upsert_stmt, 1, key.data(), static_cast<int>(key.size()), SQLITE_TRANSIENT);
        sqlite3_bind_text(upsert_stmt, 2, value.data(), static_cast<int>(value.size()), SQLITE_TRANSIENT);
        if (sqlite3_step(upsert_stmt) != SQLITE_DONE) {
            LSP_LOG_ERROR("SQLiteStore: failed to write key '%s': %s", key.c_str(), sqlite3_errmsg(m_db));
            ok = false;
            break;
        }
    }
    if (upsert_stmt) sqlite3_finalize(upsert_stmt);

    if (ok && sqlite3_exec(m_db, "COMMIT;", nullptr, nullptr, &err) != SQLITE_OK) {
        LSP_LOG_ERROR("SQLiteStore: failed to commit: %s", err ? err : "unknown error");
        sqlite3_free(err);
        ok = false;
    }
    if (ok) {
        m_persisted = m_data;
    } else {
        sqlite3_exec(m_db, "ROLLBACK;", nullptr, nullptr, nullptr);
    }
}

}  // namespace lsp
