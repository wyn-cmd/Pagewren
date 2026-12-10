// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Persistent state (reading positions, settings) in one SQLite file. No GTK, no crengine.
// Not thread-safe: use from one thread (the UI thread).
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace er {

struct BookState {
  std::string position;  // engine position string (crengine XPointer); survives re-layout
  double progress = 0;   // 0..1
};

// One book in the library. The library owns a copy of the EPUB (in booksDir()).
struct LibraryEntry {
  int64_t id = 0;
  std::string hash;       // content hash; names the copy and the cover file
  std::string title, author;
  std::string series;       // empty: not in a series
  double seriesIndex = 0;   // position in the series; 0 if unknown
  std::string path;       // absolute path of the library's copy; this is also the reading-state key
  std::string coverPath;  // absolute path of the cover thumbnail (PNG); the file may not exist
  int64_t added = 0;      // unix time
  bool started = false;   // true once the book has been opened (a reading state exists)
  double progress = 0;    // 0..1, meaningful only when started
};

// A bookmark: a place in a book. The position is an engine position string, so it survives re-layout.
struct Bookmark {
  int64_t id = 0;
  std::string position;
  std::string chapter;  // chapter title at the time (may be empty)
  std::string snippet;  // first words of the page at the time
  int64_t created = 0;  // unix time
};

// A highlighted passage with an optional note. Start and end are engine position strings (crengine
// XPointers), so a highlight survives re-layout and its page is looked up in the current layout.
struct Highlight {
  int64_t id = 0;
  std::string start, end;
  std::string text;     // the highlighted text at the time (lists and exports show this, not the book)
  std::string note;     // empty: no note
  std::string chapter;  // chapter title at the time (may be empty)
  int color = 0;        // 0..3, an index into the UI's colour table
  int64_t created = 0;  // unix time
};

// Non-cryptographic 64-bit content hash (FNV-1a) as 16 hex digits; empty string if unreadable.
// Used to detect the same file being added twice and to name files; not for security.
std::string hashFile(const std::string& path);

// The local calendar day of a unix time, as YYYY-MM-DD (the day reading statistics are grouped by).
std::string localDayString(int64_t when);

class Store {
 public:
  // $XDG_DATA_HOME/pagewren/pagewren.db (default ~/.local/share/pagewren/pagewren.db).
  static std::string defaultPath();
  // Opens or creates the database, creating parent directories. Returns null on failure
  // (including a database written by a newer schema version).
  static std::unique_ptr<Store> open(const std::string& path);
  ~Store();
  Store(const Store&) = delete;
  Store& operator=(const Store&) = delete;

  std::optional<BookState> bookState(const std::string& bookPath);
  bool saveBookState(const std::string& bookPath, const BookState& state);

  std::optional<int> intSetting(const std::string& key);
  bool setIntSetting(const std::string& key, int value);

  // ---- reading statistics (local only; keyed by the book copy's path) ----
  // Adds reading time and pages to a session (a new one when session is empty) and to the local day and
  // hour of "when". Returns the session id, or nothing on failure.
  std::optional<int64_t> recordReading(std::optional<int64_t> session, const std::string& bookPath, int64_t when,
                                       int seconds, int pages);
  // Records the first time the book counted as finished; a later call keeps the first time.
  bool markFinished(const std::string& bookPath, int64_t when);
  struct ReadingDay { std::string day; int64_t seconds = 0, pages = 0; };  // day: YYYY-MM-DD, local
  struct ReadingHour { int weekday = 0, hour = 0; int64_t seconds = 0; };  // weekday 0 (Sunday) to 6, local
  struct SessionSummary { int64_t count = 0, seconds = 0, pages = 0; };
  struct BookReading {
    std::string bookPath;
    int64_t seconds = 0, pages = 0, sessions = 0;
    std::optional<int64_t> finished;  // not limited to the period
  };
  // Totals for the period [from, to] in unix time (from 0 for all time). Reading time is grouped by local day.
  std::vector<ReadingDay> readingDays(int64_t from, int64_t to);
  std::vector<ReadingHour> readingByHour(int64_t from, int64_t to);
  SessionSummary sessionSummary(int64_t from, int64_t to);  // sessions that started in the period
  int64_t finishedCount(int64_t from, int64_t to);          // books first finished in the period
  std::vector<BookReading> bookReadings(int64_t from, int64_t to);  // most seconds first

  // Per-book overrides of app settings (keys "font_px" and "theme"). Removed with the library copy.
  std::optional<int> bookIntSetting(const std::string& bookPath, const std::string& key);
  bool setBookIntSetting(const std::string& bookPath, const std::string& key, int value);
  bool removeBookIntSetting(const std::string& bookPath, const std::string& key);

  // ---- bookmarks (keyed by the book copy's path, like the reading state) ----
  std::vector<Bookmark> bookmarks(const std::string& bookPath);  // oldest first
  std::optional<int64_t> addBookmark(const std::string& bookPath, const std::string& position,
                                     const std::string& chapter, const std::string& snippet);
  bool removeBookmark(int64_t id);

  // ---- highlights and notes (keyed by the book copy's path) ----
  std::vector<Highlight> highlights(const std::string& bookPath);  // in creation order
  std::optional<int64_t> addHighlight(const std::string& bookPath, const std::string& start, const std::string& end,
                                      const std::string& text, const std::string& chapter, int color);
  bool setHighlightColor(int64_t id, int color);
  bool setHighlightNote(int64_t id, const std::string& note);
  // Moves a highlight to another range. The text and chapter are the ones at the new range.
  bool setHighlightRange(int64_t id, const std::string& start, const std::string& end, const std::string& text,
                         const std::string& chapter);
  bool removeHighlight(int64_t id);

  // ---- library ----
  // Copies of books and cover thumbnails live next to the database, under a canonical path.
  std::string booksDir() const;
  std::string coversDir() const;
  std::string bookFilePath(const std::string& hash) const;   // booksDir()/<hash>.epub
  std::string coverFilePath(const std::string& hash) const;  // coversDir()/<hash>.png

  // Most recently read or added first.
  std::vector<LibraryEntry> libraryEntries();
  std::optional<LibraryEntry> libraryEntryByHash(const std::string& hash);
  // Records a book whose copy is already at bookFilePath(hash). Returns the new id, or nullopt if
  // the hash is already in the library or the write failed.
  std::optional<int64_t> addLibraryEntry(const std::string& hash, const std::string& title, const std::string& author,
                                         const std::string& series = "", double seriesIndex = 0);
  // Edits the details the library shows (the book file is not touched). Marks the series as settled, so the reader
  // does not fill it in from the book later. False if there is no such book.
  bool setLibraryDetails(int64_t id, const std::string& title, const std::string& author, const std::string& series,
                         double seriesIndex);
  // For books imported before the library knew about series: records the series read from the book itself, once.
  // Does nothing for a book whose series was already read or edited, or one that is not in the library.
  bool fillLibrarySeries(const std::string& bookPath, const std::string& series, double seriesIndex);
  // Deletes the copy and the cover from disk, then the library row and the reading state. Returns
  // false, changing nothing in the database, if the copy cannot be deleted.
  bool removeLibraryEntry(int64_t id);

 private:
  struct Impl;
  explicit Store(std::unique_ptr<Impl> impl);
  std::unique_ptr<Impl> impl_;
};

}  // namespace er
