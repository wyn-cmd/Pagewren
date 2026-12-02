// SPDX-License-Identifier: GPL-3.0-or-later
#include "store.h"

#include <sqlite3.h>

#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>

namespace er {
namespace {

constexpr int kSchemaVersion = 1;

struct Stmt {
  Stmt(sqlite3* db, const char* sql) { ok = sqlite3_prepare_v2(db, sql, -1, &s, nullptr) == SQLITE_OK; }
  ~Stmt() { sqlite3_finalize(s); }
  Stmt(const Stmt&) = delete;
  Stmt& operator=(const Stmt&) = delete;
  void text(int i, const std::string& v) { sqlite3_bind_text(s, i, v.c_str(), static_cast<int>(v.size()), SQLITE_TRANSIENT); }
  sqlite3_stmt* s = nullptr;
  bool ok = false;
};

}  // namespace

struct Store::Impl {
  ~Impl() { if (db) sqlite3_close(db); }
  sqlite3* db = nullptr;
  bool exec(const char* sql) {
    char* err = nullptr;
    if (sqlite3_exec(db, sql, nullptr, nullptr, &err) != SQLITE_OK) {
      std::fprintf(stderr, "store: %s\n", err ? err : "sqlite error");
      sqlite3_free(err);
      return false;
    }
    return true;
  }
};

Store::Store(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
Store::~Store() = default;

std::string Store::defaultPath() {
  const char* xdg = std::getenv("XDG_DATA_HOME");
  const char* home = std::getenv("HOME");
  std::filesystem::path base;
  if (xdg && *xdg) base = xdg;
  else if (home && *home) base = std::filesystem::path(home) / ".local" / "share";
  else base = std::filesystem::temp_directory_path();
  return (base / "pagewren" / "pagewren.db").string();
}

std::unique_ptr<Store> Store::open(const std::string& path) {
  std::error_code ec;
  std::filesystem::create_directories(std::filesystem::path(path).parent_path(), ec);
  auto impl = std::make_unique<Impl>();
  if (sqlite3_open(path.c_str(), &impl->db) != SQLITE_OK) {
    std::fprintf(stderr, "store: cannot open %s\n", path.c_str());
    return nullptr;
  }
  sqlite3_busy_timeout(impl->db, 2000);
  // WAL + NORMAL: a write per page turn must not cost an fsync each time.
  impl->exec("PRAGMA journal_mode=WAL");
  impl->exec("PRAGMA synchronous=NORMAL");

  int version = 0;
  {
    Stmt q(impl->db, "PRAGMA user_version");
    if (!q.ok || sqlite3_step(q.s) != SQLITE_ROW) return nullptr;
    version = sqlite3_column_int(q.s, 0);
  }
  if (version > kSchemaVersion) {
    std::fprintf(stderr, "store: %s was written by a newer Pagewren (schema %d)\n", path.c_str(), version);
    return nullptr;
  }
  if (version < 1) {
    if (!impl->exec(
            "BEGIN;"
            "CREATE TABLE IF NOT EXISTS books("
            " path TEXT PRIMARY KEY,"
            " position TEXT NOT NULL,"
            " progress REAL NOT NULL DEFAULT 0,"
            " last_opened INTEGER NOT NULL);"
            "CREATE TABLE IF NOT EXISTS settings("
            " key TEXT PRIMARY KEY,"
            " value TEXT NOT NULL);"
            "PRAGMA user_version=1;"
            "COMMIT;")) {
      impl->exec("ROLLBACK");
      return nullptr;
    }
  }
  return std::unique_ptr<Store>(new Store(std::move(impl)));
}

std::optional<BookState> Store::bookState(const std::string& bookPath) {
  Stmt q(impl_->db, "SELECT position, progress FROM books WHERE path=?1");
  if (!q.ok) return std::nullopt;
  q.text(1, bookPath);
  if (sqlite3_step(q.s) != SQLITE_ROW) return std::nullopt;
  BookState st;
  const unsigned char* p = sqlite3_column_text(q.s, 0);
  st.position = p ? reinterpret_cast<const char*>(p) : "";
  st.progress = sqlite3_column_double(q.s, 1);
  return st;
}

bool Store::saveBookState(const std::string& bookPath, const BookState& state) {
  Stmt q(impl_->db,
         "INSERT INTO books(path, position, progress, last_opened) VALUES(?1, ?2, ?3, ?4)"
         " ON CONFLICT(path) DO UPDATE SET position=?2, progress=?3, last_opened=?4");
  if (!q.ok) return false;
  q.text(1, bookPath);
  q.text(2, state.position);
  sqlite3_bind_double(q.s, 3, state.progress);
  sqlite3_bind_int64(q.s, 4, static_cast<sqlite3_int64>(std::time(nullptr)));
  return sqlite3_step(q.s) == SQLITE_DONE;
}

std::optional<int> Store::intSetting(const std::string& key) {
  Stmt q(impl_->db, "SELECT value FROM settings WHERE key=?1");
  if (!q.ok) return std::nullopt;
  q.text(1, key);
  if (sqlite3_step(q.s) != SQLITE_ROW) return std::nullopt;
  return sqlite3_column_int(q.s, 0);
}

bool Store::setIntSetting(const std::string& key, int value) {
  Stmt q(impl_->db, "INSERT INTO settings(key, value) VALUES(?1, ?2) ON CONFLICT(key) DO UPDATE SET value=?2");
  if (!q.ok) return false;
  q.text(1, key);
  q.text(2, std::to_string(value));
  return sqlite3_step(q.s) == SQLITE_DONE;
}

}  // namespace er
