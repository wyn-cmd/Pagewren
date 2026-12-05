// SPDX-License-Identifier: GPL-3.0-or-later
#include "store.h"

#include <sqlite3.h>

#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>

namespace er {
namespace {

constexpr int kSchemaVersion = 4;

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

std::string hashFile(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) return "";
  uint64_t h = 1469598103934665603ull;
  char buf[1 << 16];
  while (in.read(buf, sizeof buf) || in.gcount() > 0) {
    for (std::streamsize i = 0; i < in.gcount(); ++i) h = (h ^ static_cast<unsigned char>(buf[i])) * 1099511628211ull;
  }
  if (in.bad()) return "";
  char out[17];
  std::snprintf(out, sizeof out, "%016llx", static_cast<unsigned long long>(h));
  return out;
}

struct Store::Impl {
  ~Impl() { if (db) sqlite3_close(db); }
  sqlite3* db = nullptr;
  std::string dataDir;  // canonical directory holding the database, books/ and covers/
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
  if (version < 2) {
    // Library: one row per book the library holds a copy of. The copy's file name is <hash>.epub.
    if (!impl->exec(
            "BEGIN;"
            "CREATE TABLE IF NOT EXISTS library("
            " id INTEGER PRIMARY KEY,"
            " hash TEXT NOT NULL UNIQUE,"
            " title TEXT NOT NULL,"
            " author TEXT NOT NULL,"
            " added INTEGER NOT NULL);"
            "PRAGMA user_version=2;"
            "COMMIT;")) {
      impl->exec("ROLLBACK");
      return nullptr;
    }
  }
  if (version < 3) {
    if (!impl->exec(
            "BEGIN;"
            "CREATE TABLE IF NOT EXISTS bookmarks("
            " id INTEGER PRIMARY KEY,"
            " book TEXT NOT NULL,"
            " position TEXT NOT NULL,"
            " chapter TEXT NOT NULL,"
            " snippet TEXT NOT NULL,"
            " created INTEGER NOT NULL);"
            "CREATE INDEX IF NOT EXISTS bookmarks_book ON bookmarks(book);"
            "PRAGMA user_version=3;"
            "COMMIT;")) {
      impl->exec("ROLLBACK");
      return nullptr;
    }
  }
  if (version < 4) {
    if (!impl->exec(
            "BEGIN;"
            "CREATE TABLE IF NOT EXISTS highlights("
            " id INTEGER PRIMARY KEY,"
            " book TEXT NOT NULL,"
            " start TEXT NOT NULL,"
            " end TEXT NOT NULL,"
            " text TEXT NOT NULL,"
            " note TEXT NOT NULL DEFAULT '',"
            " chapter TEXT NOT NULL DEFAULT '',"
            " color INTEGER NOT NULL DEFAULT 0,"
            " created INTEGER NOT NULL);"
            "CREATE INDEX IF NOT EXISTS highlights_book ON highlights(book);"
            "PRAGMA user_version=4;"
            "COMMIT;")) {
      impl->exec("ROLLBACK");
      return nullptr;
    }
  }
  // Canonical, so paths built here match the canonical keys the reader saves reading state under.
  std::filesystem::path dir = std::filesystem::path(path).parent_path();
  if (dir.empty()) dir = ".";
  std::filesystem::path canon = std::filesystem::canonical(dir, ec);
  impl->dataDir = (ec ? std::filesystem::absolute(dir) : canon).string();
  std::filesystem::create_directories(std::filesystem::path(impl->dataDir) / "books", ec);
  std::filesystem::create_directories(std::filesystem::path(impl->dataDir) / "covers", ec);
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


std::vector<Bookmark> Store::bookmarks(const std::string& bookPath) {
  std::vector<Bookmark> out;
  Stmt q(impl_->db, "SELECT id, position, chapter, snippet, created FROM bookmarks WHERE book=?1 ORDER BY created, id");
  if (!q.ok) return out;
  q.text(1, bookPath);
  auto col = [&](int i) {
    const unsigned char* p = sqlite3_column_text(q.s, i);
    return std::string(p ? reinterpret_cast<const char*>(p) : "");
  };
  while (sqlite3_step(q.s) == SQLITE_ROW) {
    Bookmark b;
    b.id = sqlite3_column_int64(q.s, 0);
    b.position = col(1);
    b.chapter = col(2);
    b.snippet = col(3);
    b.created = sqlite3_column_int64(q.s, 4);
    out.push_back(std::move(b));
  }
  return out;
}

std::optional<int64_t> Store::addBookmark(const std::string& bookPath, const std::string& position,
                                          const std::string& chapter, const std::string& snippet) {
  Stmt q(impl_->db, "INSERT INTO bookmarks(book, position, chapter, snippet, created) VALUES(?1, ?2, ?3, ?4, ?5)");
  if (!q.ok) return std::nullopt;
  q.text(1, bookPath);
  q.text(2, position);
  q.text(3, chapter);
  q.text(4, snippet);
  sqlite3_bind_int64(q.s, 5, static_cast<sqlite3_int64>(std::time(nullptr)));
  if (sqlite3_step(q.s) != SQLITE_DONE) return std::nullopt;
  return sqlite3_last_insert_rowid(impl_->db);
}

std::vector<Highlight> Store::highlights(const std::string& bookPath) {
  std::vector<Highlight> out;
  Stmt q(impl_->db, "SELECT id, start, end, text, note, chapter, color, created FROM highlights WHERE book=?1 ORDER BY created, id");
  if (!q.ok) return out;
  q.text(1, bookPath);
  auto col = [&](int i) {
    const unsigned char* p = sqlite3_column_text(q.s, i);
    return std::string(p ? reinterpret_cast<const char*>(p) : "");
  };
  while (sqlite3_step(q.s) == SQLITE_ROW) {
    Highlight h;
    h.id = sqlite3_column_int64(q.s, 0);
    h.start = col(1);
    h.end = col(2);
    h.text = col(3);
    h.note = col(4);
    h.chapter = col(5);
    h.color = sqlite3_column_int(q.s, 6);
    h.created = sqlite3_column_int64(q.s, 7);
    out.push_back(std::move(h));
  }
  return out;
}

std::optional<int64_t> Store::addHighlight(const std::string& bookPath, const std::string& start, const std::string& end,
                                           const std::string& text, const std::string& chapter, int color) {
  Stmt q(impl_->db, "INSERT INTO highlights(book, start, end, text, chapter, color, created) VALUES(?1, ?2, ?3, ?4, ?5, ?6, ?7)");
  if (!q.ok) return std::nullopt;
  q.text(1, bookPath);
  q.text(2, start);
  q.text(3, end);
  q.text(4, text);
  q.text(5, chapter);
  sqlite3_bind_int(q.s, 6, color);
  sqlite3_bind_int64(q.s, 7, static_cast<sqlite3_int64>(std::time(nullptr)));
  if (sqlite3_step(q.s) != SQLITE_DONE) return std::nullopt;
  return sqlite3_last_insert_rowid(impl_->db);
}

bool Store::setHighlightColor(int64_t id, int color) {
  Stmt q(impl_->db, "UPDATE highlights SET color=?2 WHERE id=?1");
  if (!q.ok) return false;
  sqlite3_bind_int64(q.s, 1, id);
  sqlite3_bind_int(q.s, 2, color);
  return sqlite3_step(q.s) == SQLITE_DONE && sqlite3_changes(impl_->db) == 1;
}

bool Store::setHighlightNote(int64_t id, const std::string& note) {
  Stmt q(impl_->db, "UPDATE highlights SET note=?2 WHERE id=?1");
  if (!q.ok) return false;
  sqlite3_bind_int64(q.s, 1, id);
  q.text(2, note);
  return sqlite3_step(q.s) == SQLITE_DONE && sqlite3_changes(impl_->db) == 1;
}

bool Store::setHighlightRange(int64_t id, const std::string& start, const std::string& end, const std::string& text,
                              const std::string& chapter) {
  Stmt q(impl_->db, "UPDATE highlights SET start=?2, end=?3, text=?4, chapter=?5 WHERE id=?1");
  if (!q.ok) return false;
  sqlite3_bind_int64(q.s, 1, id);
  q.text(2, start);
  q.text(3, end);
  q.text(4, text);
  q.text(5, chapter);
  return sqlite3_step(q.s) == SQLITE_DONE && sqlite3_changes(impl_->db) == 1;
}

bool Store::removeHighlight(int64_t id) {
  Stmt q(impl_->db, "DELETE FROM highlights WHERE id=?1");
  if (!q.ok) return false;
  sqlite3_bind_int64(q.s, 1, id);
  return sqlite3_step(q.s) == SQLITE_DONE;
}

bool Store::removeBookmark(int64_t id) {
  Stmt q(impl_->db, "DELETE FROM bookmarks WHERE id=?1");
  if (!q.ok) return false;
  sqlite3_bind_int64(q.s, 1, id);
  return sqlite3_step(q.s) == SQLITE_DONE;
}

std::string Store::booksDir() const { return impl_->dataDir + "/books"; }
std::string Store::coversDir() const { return impl_->dataDir + "/covers"; }
std::string Store::bookFilePath(const std::string& hash) const { return booksDir() + "/" + hash + ".epub"; }
std::string Store::coverFilePath(const std::string& hash) const { return coversDir() + "/" + hash + ".png"; }

namespace {
std::string colText(sqlite3_stmt* s, int i) {
  const unsigned char* p = sqlite3_column_text(s, i);
  return p ? reinterpret_cast<const char*>(p) : "";
}
}  // namespace

std::vector<LibraryEntry> Store::libraryEntries() {
  std::vector<LibraryEntry> out;
  // Reading state is keyed by the copy's path; recent reading sorts first, never-opened books by date added.
  Stmt q(impl_->db,
         "SELECT l.id, l.hash, l.title, l.author, l.added, b.progress"
         " FROM library l LEFT JOIN books b ON b.path = ?1 || l.hash || '.epub'"
         " ORDER BY COALESCE(b.last_opened, l.added) DESC, l.id DESC");
  if (!q.ok) return out;
  q.text(1, booksDir() + "/");
  while (sqlite3_step(q.s) == SQLITE_ROW) {
    LibraryEntry e;
    e.id = sqlite3_column_int64(q.s, 0);
    e.hash = colText(q.s, 1);
    e.title = colText(q.s, 2);
    e.author = colText(q.s, 3);
    e.added = sqlite3_column_int64(q.s, 4);
    e.started = sqlite3_column_type(q.s, 5) != SQLITE_NULL;
    e.progress = e.started ? sqlite3_column_double(q.s, 5) : 0;
    e.path = bookFilePath(e.hash);
    e.coverPath = coverFilePath(e.hash);
    out.push_back(std::move(e));
  }
  return out;
}

std::optional<LibraryEntry> Store::libraryEntryByHash(const std::string& hash) {
  for (auto& e : libraryEntries())
    if (e.hash == hash) return e;
  return std::nullopt;
}

std::optional<int64_t> Store::addLibraryEntry(const std::string& hash, const std::string& title, const std::string& author) {
  Stmt q(impl_->db, "INSERT INTO library(hash, title, author, added) VALUES(?1, ?2, ?3, ?4)");
  if (!q.ok) return std::nullopt;
  q.text(1, hash);
  q.text(2, title);
  q.text(3, author);
  sqlite3_bind_int64(q.s, 4, static_cast<sqlite3_int64>(std::time(nullptr)));
  if (sqlite3_step(q.s) != SQLITE_DONE) return std::nullopt;  // includes a duplicate hash
  return sqlite3_last_insert_rowid(impl_->db);
}

bool Store::removeLibraryEntry(int64_t id) {
  std::string hash;
  {
    Stmt q(impl_->db, "SELECT hash FROM library WHERE id=?1");
    if (!q.ok) return false;
    sqlite3_bind_int64(q.s, 1, id);
    if (sqlite3_step(q.s) != SQLITE_ROW) return false;
    hash = colText(q.s, 0);
  }
  // Files first: if the copy cannot be deleted the book stays in the library and the user is told.
  std::error_code ec;
  std::filesystem::remove(bookFilePath(hash), ec);
  if (ec) {
    std::fprintf(stderr, "store: cannot delete %s: %s\n", bookFilePath(hash).c_str(), ec.message().c_str());
    return false;
  }
  std::filesystem::remove(coverFilePath(hash), ec);  // a leftover thumbnail is harmless
  Stmt d1(impl_->db, "DELETE FROM books WHERE path=?1");
  Stmt d2(impl_->db, "DELETE FROM library WHERE id=?1");
  Stmt d3(impl_->db, "DELETE FROM bookmarks WHERE book=?1");
  Stmt d4(impl_->db, "DELETE FROM highlights WHERE book=?1");
  if (!d1.ok || !d2.ok || !d3.ok || !d4.ok) return false;
  d1.text(1, bookFilePath(hash));
  d3.text(1, bookFilePath(hash));
  d4.text(1, bookFilePath(hash));
  sqlite3_bind_int64(d2.s, 1, id);
  return sqlite3_step(d1.s) == SQLITE_DONE && sqlite3_step(d3.s) == SQLITE_DONE && sqlite3_step(d4.s) == SQLITE_DONE &&
         sqlite3_step(d2.s) == SQLITE_DONE;
}

}  // namespace er
