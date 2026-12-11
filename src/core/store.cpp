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

constexpr int kSchemaVersion = 7;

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
  if (version < 5) {
    // Per-book overrides of app settings (font size, theme): one row per book and key.
    if (!impl->exec(
            "BEGIN;"
            "CREATE TABLE IF NOT EXISTS book_settings("
            " book TEXT NOT NULL,"
            " key TEXT NOT NULL,"
            " value INTEGER NOT NULL,"
            " PRIMARY KEY(book, key));"
            "PRAGMA user_version=5;"
            "COMMIT;")) {
      impl->exec("ROLLBACK");
      return nullptr;
    }
  }
  if (version < 6) {
    // Reading statistics (local only). Sessions are sittings; reading_log holds time and pages per local
    // day, hour and book; reading_finished holds the first time a book reached the finished threshold.
    if (!impl->exec(
            "BEGIN;"
            "CREATE TABLE IF NOT EXISTS reading_sessions("
            " id INTEGER PRIMARY KEY,"
            " book TEXT NOT NULL,"
            " started INTEGER NOT NULL,"
            " ended INTEGER NOT NULL,"
            " seconds INTEGER NOT NULL DEFAULT 0,"
            " pages INTEGER NOT NULL DEFAULT 0);"
            "CREATE INDEX IF NOT EXISTS reading_sessions_book ON reading_sessions(book);"
            "CREATE INDEX IF NOT EXISTS reading_sessions_started ON reading_sessions(started);"
            "CREATE TABLE IF NOT EXISTS reading_log("
            " day TEXT NOT NULL,"
            " hour INTEGER NOT NULL,"
            " book TEXT NOT NULL,"
            " seconds INTEGER NOT NULL DEFAULT 0,"
            " pages INTEGER NOT NULL DEFAULT 0,"
            " PRIMARY KEY(day, hour, book));"
            "CREATE INDEX IF NOT EXISTS reading_log_book ON reading_log(book);"
            "CREATE TABLE IF NOT EXISTS reading_finished("
            " book TEXT PRIMARY KEY,"
            " finished INTEGER NOT NULL);"
            "PRAGMA user_version=6;"
            "COMMIT;")) {
      impl->exec("ROLLBACK");
      return nullptr;
    }
  }
  if (version < 7) {
    // Series for the library grid. series_checked is 0 until the series was read from the book or edited, so an
    // older row can be filled in the first time its book is opened.
    if (!impl->exec(
            "BEGIN;"
            "ALTER TABLE library ADD COLUMN series TEXT NOT NULL DEFAULT '';"
            "ALTER TABLE library ADD COLUMN series_index REAL NOT NULL DEFAULT 0;"
            "ALTER TABLE library ADD COLUMN series_checked INTEGER NOT NULL DEFAULT 0;"
            "PRAGMA user_version=7;"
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


std::optional<int> Store::bookIntSetting(const std::string& bookPath, const std::string& key) {
  Stmt q(impl_->db, "SELECT value FROM book_settings WHERE book=?1 AND key=?2");
  if (!q.ok) return std::nullopt;
  q.text(1, bookPath);
  q.text(2, key);
  if (sqlite3_step(q.s) != SQLITE_ROW) return std::nullopt;
  return sqlite3_column_int(q.s, 0);
}

bool Store::setBookIntSetting(const std::string& bookPath, const std::string& key, int value) {
  Stmt q(impl_->db, "INSERT INTO book_settings(book, key, value) VALUES(?1, ?2, ?3) ON CONFLICT(book, key) DO UPDATE SET value=?3");
  if (!q.ok) return false;
  q.text(1, bookPath);
  q.text(2, key);
  sqlite3_bind_int(q.s, 3, value);
  return sqlite3_step(q.s) == SQLITE_DONE;
}

bool Store::removeBookIntSetting(const std::string& bookPath, const std::string& key) {
  Stmt q(impl_->db, "DELETE FROM book_settings WHERE book=?1 AND key=?2");
  if (!q.ok) return false;
  q.text(1, bookPath);
  q.text(2, key);
  return sqlite3_step(q.s) == SQLITE_DONE;
}

namespace {
std::string colText(sqlite3_stmt* s, int i) {
  const unsigned char* p = sqlite3_column_text(s, i);
  return p ? reinterpret_cast<const char*>(p) : "";
}
}  // namespace

std::vector<Bookmark> Store::bookmarks(const std::string& bookPath) {
  std::vector<Bookmark> out;
  Stmt q(impl_->db, "SELECT id, position, chapter, snippet, created FROM bookmarks WHERE book=?1 ORDER BY created, id");
  if (!q.ok) return out;
  q.text(1, bookPath);
  while (sqlite3_step(q.s) == SQLITE_ROW) {
    Bookmark b;
    b.id = sqlite3_column_int64(q.s, 0);
    b.position = colText(q.s, 1);
    b.chapter = colText(q.s, 2);
    b.snippet = colText(q.s, 3);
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
  while (sqlite3_step(q.s) == SQLITE_ROW) {
    Highlight h;
    h.id = sqlite3_column_int64(q.s, 0);
    h.start = colText(q.s, 1);
    h.end = colText(q.s, 2);
    h.text = colText(q.s, 3);
    h.note = colText(q.s, 4);
    h.chapter = colText(q.s, 5);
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

std::vector<LibraryEntry> Store::libraryEntries() {
  std::vector<LibraryEntry> out;
  // Reading state is keyed by the copy's path; recent reading sorts first, never-opened books by date added.
  Stmt q(impl_->db,
         "SELECT l.id, l.hash, l.title, l.author, l.added, b.progress, l.series, l.series_index"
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
    e.series = colText(q.s, 6);
    e.seriesIndex = sqlite3_column_double(q.s, 7);
    e.path = bookFilePath(e.hash);
    e.coverPath = coverFilePath(e.hash);
    out.push_back(std::move(e));
  }
  return out;
}

std::optional<LibraryEntry> Store::libraryEntryByHash(const std::string& hash) {
  Stmt q(impl_->db,
         "SELECT l.id, l.hash, l.title, l.author, l.added, b.progress, l.series, l.series_index"
         " FROM library l LEFT JOIN books b ON b.path = ?1 || l.hash || '.epub'"
         " WHERE l.hash=?2 LIMIT 1");
  if (!q.ok) return std::nullopt;
  q.text(1, booksDir() + "/");
  q.text(2, hash);
  if (sqlite3_step(q.s) != SQLITE_ROW) return std::nullopt;
  LibraryEntry e;
  e.id = sqlite3_column_int64(q.s, 0);
  e.hash = colText(q.s, 1);
  e.title = colText(q.s, 2);
  e.author = colText(q.s, 3);
  e.added = sqlite3_column_int64(q.s, 4);
  e.started = sqlite3_column_type(q.s, 5) != SQLITE_NULL;
  e.progress = e.started ? sqlite3_column_double(q.s, 5) : 0;
  e.series = colText(q.s, 6);
  e.seriesIndex = sqlite3_column_double(q.s, 7);
  e.path = bookFilePath(e.hash);
  e.coverPath = coverFilePath(e.hash);
  return e;
}

std::optional<int64_t> Store::addLibraryEntry(const std::string& hash, const std::string& title, const std::string& author,
                                              const std::string& series, double seriesIndex) {
  Stmt q(impl_->db,
         "INSERT INTO library(hash, title, author, added, series, series_index, series_checked) VALUES(?1, ?2, ?3, ?4, ?5, ?6, 1)");
  if (!q.ok) return std::nullopt;
  q.text(1, hash);
  q.text(2, title);
  q.text(3, author);
  sqlite3_bind_int64(q.s, 4, static_cast<sqlite3_int64>(std::time(nullptr)));
  q.text(5, series);
  sqlite3_bind_double(q.s, 6, series.empty() ? 0 : seriesIndex);
  if (sqlite3_step(q.s) != SQLITE_DONE) return std::nullopt;  // includes a duplicate hash
  return sqlite3_last_insert_rowid(impl_->db);
}

bool Store::setLibraryDetails(int64_t id, const std::string& title, const std::string& author, const std::string& series,
                              double seriesIndex) {
  Stmt q(impl_->db,
         "UPDATE library SET title=?1, author=?2, series=?3, series_index=?4, series_checked=1 WHERE id=?5");
  if (!q.ok) return false;
  q.text(1, title);
  q.text(2, author);
  q.text(3, series);
  sqlite3_bind_double(q.s, 4, series.empty() ? 0 : seriesIndex);
  sqlite3_bind_int64(q.s, 5, id);
  return sqlite3_step(q.s) == SQLITE_DONE && sqlite3_changes(impl_->db) == 1;
}

bool Store::fillLibrarySeries(const std::string& bookPath, const std::string& series, double seriesIndex) {
  // The copy's file name is <hash>.epub; match on that and on the directory, as the reading state does.
  Stmt q(impl_->db,
         "UPDATE library SET series=?1, series_index=?2, series_checked=1"
         " WHERE series_checked=0 AND ?3 = ?4 || hash || '.epub'");
  if (!q.ok) return false;
  q.text(1, series);
  sqlite3_bind_double(q.s, 2, series.empty() ? 0 : seriesIndex);
  q.text(3, bookPath);
  q.text(4, booksDir() + "/");
  return sqlite3_step(q.s) == SQLITE_DONE && sqlite3_changes(impl_->db) == 1;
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
  // Everything keyed by the copy's path goes with it, reading statistics included.
  const char* const perBook[] = {
      "DELETE FROM books WHERE path=?1",
      "DELETE FROM bookmarks WHERE book=?1",
      "DELETE FROM highlights WHERE book=?1",
      "DELETE FROM book_settings WHERE book=?1",
      "DELETE FROM reading_sessions WHERE book=?1",
      "DELETE FROM reading_log WHERE book=?1",
      "DELETE FROM reading_finished WHERE book=?1",
  };
  if (!impl_->exec("BEGIN IMMEDIATE")) return false;
  bool ok = true;
  for (const char* sql : perBook) {
    Stmt d(impl_->db, sql);
    if (!d.ok) {
      ok = false;
      break;
    }
    d.text(1, bookFilePath(hash));
    if (sqlite3_step(d.s) != SQLITE_DONE) {
      ok = false;
      break;
    }
  }
  if (ok) {
    Stmt d2(impl_->db, "DELETE FROM library WHERE id=?1");
    if (!d2.ok) {
      ok = false;
    } else {
      sqlite3_bind_int64(d2.s, 1, id);
      ok = sqlite3_step(d2.s) == SQLITE_DONE;
    }
  }
  if (!ok || !impl_->exec("COMMIT")) {
    impl_->exec("ROLLBACK");
    return false;
  }
  return true;
}


std::string localDayString(int64_t when) {
  std::time_t tt = static_cast<std::time_t>(when);
  std::tm tmv{};
  char buf[16]{};
  if (localtime_r(&tt, &tmv) && std::strftime(buf, sizeof buf, "%Y-%m-%d", &tmv) > 0) return buf;
  return "";
}

namespace {
int localHour(int64_t when) {
  std::time_t tt = static_cast<std::time_t>(when);
  std::tm tmv{};
  localtime_r(&tt, &tmv);
  return tmv.tm_hour;
}
}  // namespace

std::optional<int64_t> Store::recordReading(std::optional<int64_t> session, const std::string& bookPath, int64_t when,
                                            int seconds, int pages) {
  if (seconds < 0 || pages < 0) return std::nullopt;
  if (!impl_->exec("BEGIN IMMEDIATE")) return std::nullopt;
  auto rollback = [&]() {
    impl_->exec("ROLLBACK");
    return std::optional<int64_t>{};
  };
  if (!session) {
    Stmt q(impl_->db, "INSERT INTO reading_sessions(book, started, ended) VALUES(?1, ?2, ?2)");
    if (!q.ok) return rollback();
    q.text(1, bookPath);
    sqlite3_bind_int64(q.s, 2, when);
    if (sqlite3_step(q.s) != SQLITE_DONE) return rollback();
    session = sqlite3_last_insert_rowid(impl_->db);
  }
  {
    Stmt q(impl_->db, "UPDATE reading_sessions SET ended=?2, seconds=seconds+?3, pages=pages+?4 WHERE id=?1");
    if (!q.ok) return rollback();
    sqlite3_bind_int64(q.s, 1, *session);
    sqlite3_bind_int64(q.s, 2, when);
    sqlite3_bind_int(q.s, 3, seconds);
    sqlite3_bind_int(q.s, 4, pages);
    if (sqlite3_step(q.s) != SQLITE_DONE) return rollback();
  }
  {
    Stmt q(impl_->db,
           "INSERT INTO reading_log(day, hour, book, seconds, pages) VALUES(?1, ?2, ?3, ?4, ?5) "
           "ON CONFLICT(day, hour, book) DO UPDATE SET seconds=seconds+?4, pages=pages+?5");
    if (!q.ok) return rollback();
    q.text(1, localDayString(when));
    sqlite3_bind_int(q.s, 2, localHour(when));
    q.text(3, bookPath);
    sqlite3_bind_int(q.s, 4, seconds);
    sqlite3_bind_int(q.s, 5, pages);
    if (sqlite3_step(q.s) != SQLITE_DONE) return rollback();
  }
  if (!impl_->exec("COMMIT")) return rollback();
  return session;
}

bool Store::markFinished(const std::string& bookPath, int64_t when) {
  Stmt q(impl_->db, "INSERT OR IGNORE INTO reading_finished(book, finished) VALUES(?1, ?2)");
  if (!q.ok) return false;
  q.text(1, bookPath);
  sqlite3_bind_int64(q.s, 2, when);
  return sqlite3_step(q.s) == SQLITE_DONE;
}

std::vector<Store::ReadingDay> Store::readingDays(int64_t from, int64_t to) {
  std::vector<ReadingDay> out;
  Stmt q(impl_->db,
         "SELECT day, SUM(seconds), SUM(pages) FROM reading_log WHERE day BETWEEN ?1 AND ?2 GROUP BY day ORDER BY day");
  if (!q.ok) return out;
  q.text(1, localDayString(from));
  q.text(2, localDayString(to));
  while (sqlite3_step(q.s) == SQLITE_ROW)
    out.push_back({colText(q.s, 0), sqlite3_column_int64(q.s, 1), sqlite3_column_int64(q.s, 2)});
  return out;
}

std::vector<Store::ReadingHour> Store::readingByHour(int64_t from, int64_t to) {
  std::vector<ReadingHour> out;
  Stmt q(impl_->db,
         "SELECT CAST(strftime('%w', day) AS INTEGER), hour, SUM(seconds) FROM reading_log "
         "WHERE day BETWEEN ?1 AND ?2 GROUP BY 1, 2");
  if (!q.ok) return out;
  q.text(1, localDayString(from));
  q.text(2, localDayString(to));
  while (sqlite3_step(q.s) == SQLITE_ROW)
    out.push_back({sqlite3_column_int(q.s, 0), sqlite3_column_int(q.s, 1), sqlite3_column_int64(q.s, 2)});
  return out;
}

Store::SessionSummary Store::sessionSummary(int64_t from, int64_t to) {
  SessionSummary out;
  Stmt q(impl_->db,
         "SELECT COUNT(*), COALESCE(SUM(seconds), 0), COALESCE(SUM(pages), 0) FROM reading_sessions "
         "WHERE started BETWEEN ?1 AND ?2");
  if (!q.ok) return out;
  sqlite3_bind_int64(q.s, 1, from);
  sqlite3_bind_int64(q.s, 2, to);
  if (sqlite3_step(q.s) == SQLITE_ROW) {
    out.count = sqlite3_column_int64(q.s, 0);
    out.seconds = sqlite3_column_int64(q.s, 1);
    out.pages = sqlite3_column_int64(q.s, 2);
  }
  return out;
}

int64_t Store::finishedCount(int64_t from, int64_t to) {
  Stmt q(impl_->db, "SELECT COUNT(*) FROM reading_finished WHERE finished BETWEEN ?1 AND ?2");
  if (!q.ok) return 0;
  sqlite3_bind_int64(q.s, 1, from);
  sqlite3_bind_int64(q.s, 2, to);
  return sqlite3_step(q.s) == SQLITE_ROW ? sqlite3_column_int64(q.s, 0) : 0;
}

std::vector<Store::BookReading> Store::bookReadings(int64_t from, int64_t to) {
  std::vector<BookReading> out;
  // Reading time and pages are limited to the period by local day; sessions by their start; the finished
  // time is the book's own and is not limited.
  Stmt q(impl_->db,
         "SELECT l.book, l.seconds, l.pages, COALESCE(s.n, 0), f.finished FROM "
         "(SELECT book, SUM(seconds) AS seconds, SUM(pages) AS pages FROM reading_log "
         " WHERE day BETWEEN ?1 AND ?2 GROUP BY book) AS l "
         "LEFT JOIN (SELECT book, COUNT(*) AS n FROM reading_sessions WHERE started BETWEEN ?3 AND ?4 "
         " GROUP BY book) AS s ON s.book = l.book "
         "LEFT JOIN reading_finished AS f ON f.book = l.book "
         "ORDER BY l.seconds DESC, l.book");
  if (!q.ok) return out;
  q.text(1, localDayString(from));
  q.text(2, localDayString(to));
  sqlite3_bind_int64(q.s, 3, from);
  sqlite3_bind_int64(q.s, 4, to);
  while (sqlite3_step(q.s) == SQLITE_ROW) {
    BookReading b;
    b.bookPath = colText(q.s, 0);
    b.seconds = sqlite3_column_int64(q.s, 1);
    b.pages = sqlite3_column_int64(q.s, 2);
    b.sessions = sqlite3_column_int64(q.s, 3);
    if (sqlite3_column_type(q.s, 4) != SQLITE_NULL) b.finished = sqlite3_column_int64(q.s, 4);
    out.push_back(std::move(b));
  }
  return out;
}

}  // namespace er
