// SPDX-License-Identifier: GPL-3.0-or-later
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>

#include <sqlite3.h>

#include "store.h"

#define CHECK(c) do { if (!(c)) { std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); return 1; } } while (0)

int main() {
  namespace fs = std::filesystem;
  fs::path dir = fs::temp_directory_path() / ("pagewren-store-test-" + std::to_string(std::rand()));
  fs::path db = dir / "sub" / "t.db";
  {
    auto s = er::Store::open(db.string());
    CHECK(s);
    CHECK(!s->bookState("/a.epub"));
    CHECK(!s->intSetting("font_px"));
    CHECK(s->saveBookState("/a.epub", {"/body/DocFragment[3]/body/p[7]/text().12", 0.25}));
    CHECK(s->saveBookState("/a.epub", {"/body/DocFragment[4]", 0.5}));  // upsert
    CHECK(s->setIntSetting("font_px", 26));
    CHECK(s->setIntSetting("font_px", 28));
  }
  {
    auto s = er::Store::open(db.string());  // reopen: data persisted, schema not re-created
    CHECK(s);
    auto b = s->bookState("/a.epub");
    CHECK(b && b->position == "/body/DocFragment[4]" && b->progress == 0.5);
    CHECK(!s->bookState("/b.epub"));
    CHECK(s->intSetting("font_px") == 28);
  }

  // Library: add, list with progress, duplicate rejection, remove deletes the copy.
  {
    auto s = er::Store::open(db.string());
    CHECK(s);
    CHECK(s->libraryEntries().empty());
    auto write = [](const std::string& p, const char* text) { std::ofstream(p, std::ios::binary) << text; };
    fs::path src = dir / "src.epub";
    write(src.string(), "pretend epub bytes");
    std::string h = er::hashFile(src.string());
    CHECK(h.size() == 16);
    CHECK(er::hashFile(src.string()) == h);              // stable
    write(src.string(), "pretend epub bytez");
    CHECK(er::hashFile(src.string()) != h);              // content-sensitive
    CHECK(er::hashFile((dir / "missing").string()).empty());

    write(s->bookFilePath(h), "copy");
    write(s->coverFilePath(h), "png");
    auto id = s->addLibraryEntry(h, "Title", "Author");
    CHECK(id);
    CHECK(!s->addLibraryEntry(h, "Title again", "Author"));  // same content: rejected
    auto list = s->libraryEntries();
    CHECK(list.size() == 1 && list[0].id == *id && list[0].title == "Title" && list[0].author == "Author");
    CHECK(!list[0].started);
    CHECK(list[0].path == s->bookFilePath(h) && list[0].coverPath == s->coverFilePath(h));
    CHECK(s->libraryEntryByHash(h) && !s->libraryEntryByHash("nope"));

    // A second book, read after the first was added: it sorts first, and shows progress.
    std::string h2 = "00000000000000aa";
    write(s->bookFilePath(h2), "copy2");
    CHECK(s->addLibraryEntry(h2, "Other", ""));
    CHECK(s->saveBookState(s->bookFilePath(h2), {"/body/x", 0.4}));
    list = s->libraryEntries();
    CHECK(list.size() == 2 && list[0].hash == h2 && list[0].started && list[0].progress == 0.4);
    CHECK(!list[1].started);

    // Bookmarks: per book, oldest first, removable one by one.
    CHECK(s->bookmarks(s->bookFilePath(h2)).empty());
    auto b1 = s->addBookmark(s->bookFilePath(h2), "/body/a", "Chapter 1", "It was a dark and stormy night");
    auto b2 = s->addBookmark(s->bookFilePath(h2), "/body/b", "", "Second");
    auto b3 = s->addBookmark(s->bookFilePath(h), "/body/c", "Ch", "Other book");
    CHECK(b1 && b2 && b3 && *b1 != *b2);
    auto marks = s->bookmarks(s->bookFilePath(h2));
    CHECK(marks.size() == 2 && marks[0].id == *b1 && marks[0].position == "/body/a" && marks[0].chapter == "Chapter 1" &&
          marks[0].snippet == "It was a dark and stormy night" && marks[1].id == *b2 && marks[1].chapter.empty());
    CHECK(s->removeBookmark(*b2));
    CHECK(s->bookmarks(s->bookFilePath(h2)).size() == 1);
    CHECK(s->bookmarks(s->bookFilePath(h)).size() == 1);

    // Highlights: per book, in creation order, with a colour and an optional note.
    CHECK(s->highlights(s->bookFilePath(h2)).empty());
    auto h1 = s->addHighlight(s->bookFilePath(h2), "/body/a.3", "/body/a.19", "dark and stormy", "Chapter 1", 2);
    auto h2b = s->addHighlight(s->bookFilePath(h2), "/body/b.0", "/body/b.7", "Second", "", 0);
    auto h3 = s->addHighlight(s->bookFilePath(h), "/body/c.0", "/body/c.4", "Other book", "Ch", 1);
    CHECK(h1 && h2b && h3 && *h1 != *h2b);
    auto hl = s->highlights(s->bookFilePath(h2));
    CHECK(hl.size() == 2 && hl[0].id == *h1 && hl[0].start == "/body/a.3" && hl[0].end == "/body/a.19" &&
          hl[0].text == "dark and stormy" && hl[0].color == 2 && hl[0].note.empty() && hl[1].chapter.empty());
    CHECK(s->setHighlightNote(*h1, "A good opening, with \"quotes\" and 'apostrophes'; DROP TABLE highlights;"));
    CHECK(s->setHighlightColor(*h1, 3));
    CHECK(!s->setHighlightNote(9999, "no such highlight") && !s->setHighlightColor(9999, 1));
    hl = s->highlights(s->bookFilePath(h2));
    CHECK(hl[0].color == 3 && hl[0].note.find("DROP TABLE") != std::string::npos);
    CHECK(s->setHighlightNote(*h1, ""));  // clearing a note
    CHECK(s->highlights(s->bookFilePath(h2))[0].note.empty());
    // Moving the range keeps the colour and note, and replaces the range, text and chapter.
    CHECK(s->setHighlightNote(*h1, "kept"));
    CHECK(s->setHighlightRange(*h1, "/body/a.5", "/body/a.40", "stormy night", "Chapter 2"));
    CHECK(!s->setHighlightRange(9999, "/x", "/y", "none", "none"));
    hl = s->highlights(s->bookFilePath(h2));
    CHECK(hl[0].start == "/body/a.5" && hl[0].end == "/body/a.40" && hl[0].text == "stormy night");
    CHECK(hl[0].chapter == "Chapter 2" && hl[0].color == 3 && hl[0].note == "kept");  // colour 3 from above
    CHECK(s->removeHighlight(*h2b));
    CHECK(s->highlights(s->bookFilePath(h2)).size() == 1 && s->highlights(s->bookFilePath(h)).size() == 1);

    // Remove: the copy, the cover, the row, the reading state, the bookmarks and the highlights all go; the other book stays.
    CHECK(s->removeLibraryEntry(list[0].id));
    CHECK(!fs::exists(s->bookFilePath(h2)));
    CHECK(!s->bookState(s->bookFilePath(h2)));
    CHECK(s->bookmarks(s->bookFilePath(h2)).empty() && s->highlights(s->bookFilePath(h2)).empty());
    CHECK(s->bookmarks(s->bookFilePath(h)).size() == 1);  // the other book keeps its bookmarks
    CHECK(s->highlights(s->bookFilePath(h)).size() == 1);
    CHECK(s->libraryEntries().size() == 1 && fs::exists(s->bookFilePath(h)));
    CHECK(s->removeLibraryEntry(*id));
    CHECK(!fs::exists(s->bookFilePath(h)) && !fs::exists(s->coverFilePath(h)));
    CHECK(s->bookmarks(s->bookFilePath(h)).empty() && s->highlights(s->bookFilePath(h)).empty());
    CHECK(s->libraryEntries().empty());
    CHECK(!s->removeLibraryEntry(*id));  // already gone
  }

  // Upgrade from a version-1 database keeps reading state and adds the library table.
  {
    fs::path old = dir / "v1" / "old.db";
    fs::create_directories(old.parent_path());
    sqlite3* raw = nullptr;
    CHECK(sqlite3_open(old.string().c_str(), &raw) == SQLITE_OK);
    CHECK(sqlite3_exec(raw,
                       "CREATE TABLE books(path TEXT PRIMARY KEY, position TEXT NOT NULL, progress REAL NOT NULL DEFAULT 0, last_opened INTEGER NOT NULL);"
                       "CREATE TABLE settings(key TEXT PRIMARY KEY, value TEXT NOT NULL);"
                       "INSERT INTO books VALUES('/old.epub','/p',0.3,1);"
                       "PRAGMA user_version=1;",
                       nullptr, nullptr, nullptr) == SQLITE_OK);
    sqlite3_close(raw);
    auto s = er::Store::open(old.string());
    CHECK(s);
    CHECK(s->bookState("/old.epub") && s->libraryEntries().empty());
    CHECK(s->addLibraryEntry("0123456789abcdef", "T", "A"));
    CHECK(s->addBookmark("/old.epub", "/p", "", "x"));  // the v3 table exists after upgrading
    CHECK(s->addHighlight("/old.epub", "/p.0", "/p.3", "xyz", "", 0));  // and the v4 one
  }
  // Per-book settings: one value per book and key, kept apart per book, removed with the library copy.
  {
    auto s = er::Store::open(db.string());
    CHECK(s);
    CHECK(!s->bookIntSetting("/x.epub", "theme"));
    CHECK(s->setBookIntSetting("/x.epub", "theme", 2));
    CHECK(s->setBookIntSetting("/x.epub", "font_px", 26));
    CHECK(s->setBookIntSetting("/x.epub", "theme", 3));  // upsert
    CHECK(s->bookIntSetting("/x.epub", "theme") == 3);
    CHECK(s->bookIntSetting("/x.epub", "font_px") == 26);
    CHECK(!s->bookIntSetting("/y.epub", "theme"));
    CHECK(s->intSetting("font_px") == 28);  // the app-wide value is untouched
    CHECK(s->removeBookIntSetting("/x.epub", "font_px"));
    CHECK(!s->bookIntSetting("/x.epub", "font_px"));
    CHECK(s->bookIntSetting("/x.epub", "theme") == 3);
    std::string h = "abcdef0123456789";
    std::string copy = s->bookFilePath(h);
    std::ofstream(copy, std::ios::binary) << "copy";
    auto id = s->addLibraryEntry(h, "T", "A");
    CHECK(id);
    CHECK(s->setBookIntSetting(copy, "theme", 1));
    CHECK(s->removeLibraryEntry(*id));
    CHECK(!s->bookIntSetting(copy, "theme"));
  }

  // Reading statistics: sessions, per-day and per-hour totals, finishes, and removal with the library copy.
  {
    auto s = er::Store::open(db.string());
    CHECK(s);
    const int64_t t0 = 1767225600;  // 2026-01-01 00:00 UTC
    auto sess = s->recordReading(std::nullopt, "/r.epub", t0 + 36000, 0, 2);
    CHECK(sess);
    CHECK(s->recordReading(sess, "/r.epub", t0 + 36060, 60, 2));
    CHECK(s->recordReading(sess, "/r.epub", t0 + 36120, 60, 2));
    auto sess2 = s->recordReading(std::nullopt, "/q.epub", t0 + 2 * 86400 + 72000, 0, 1);
    CHECK(sess2 && *sess2 != *sess);
    auto days = s->readingDays(0, t0 + 5 * 86400);
    CHECK(days.size() == 2);
    CHECK(days[0].day == er::localDayString(t0 + 36000) && days[0].seconds == 120 && days[0].pages == 6);
    CHECK(days[1].day == er::localDayString(t0 + 2 * 86400 + 72000) && days[1].pages == 1);
    int64_t hourSum = 0;
    for (auto& h : s->readingByHour(0, t0 + 5 * 86400)) hourSum += h.seconds;
    CHECK(hourSum == 120);
    auto ss = s->sessionSummary(0, t0 + 5 * 86400);
    CHECK(ss.count == 2 && ss.seconds == 120 && ss.pages == 7);
    CHECK(s->markFinished("/r.epub", t0 + 100));
    CHECK(s->markFinished("/r.epub", t0 + 999));  // ignored: the first time stays
    CHECK(s->finishedCount(0, t0 + 5000) == 1);
    CHECK(s->finishedCount(t0 + 200, t0 + 5000) == 0);
    auto books = s->bookReadings(0, t0 + 5 * 86400);
    CHECK(books.size() == 2 && books[0].bookPath == "/r.epub" && books[0].seconds == 120 && books[0].sessions == 1);
    CHECK(books[0].finished && *books[0].finished == t0 + 100);
    // A library copy's statistics go with it.
    std::string h = "fedcba9876543210";
    std::string copy = s->bookFilePath(h);
    std::ofstream(copy, std::ios::binary) << "copy";
    auto id = s->addLibraryEntry(h, "T", "A");
    CHECK(id);
    CHECK(s->recordReading(std::nullopt, copy, t0 + 40000, 30, 3));
    CHECK(s->markFinished(copy, t0 + 40000));
    CHECK(s->removeLibraryEntry(*id));
    CHECK(s->bookReadings(0, t0 + 5 * 86400).size() == 2);
    CHECK(s->finishedCount(0, t0 + 50000) == 1);
  }

  // Series and edited details: stored with the entry, edited in place, filled in once for an older row.
  {
    auto s = er::Store::open(db.string());
    CHECK(s);
    auto id = s->addLibraryEntry("1111111111111111", "Dune", "Frank Herbert", "Dune Chronicles", 1);
    CHECK(id);
    auto list = s->libraryEntries();
    CHECK(list.size() == 1 && list[0].series == "Dune Chronicles" && list[0].seriesIndex == 1);
    CHECK(s->setLibraryDetails(*id, "Dune Messiah", "F. Herbert", "Dune Chronicles", 2));
    list = s->libraryEntries();
    CHECK(list[0].title == "Dune Messiah" && list[0].author == "F. Herbert" && list[0].seriesIndex == 2);
    CHECK(s->setLibraryDetails(*id, "Dune Messiah", "F. Herbert", "", 7));  // no series: the index is dropped
    list = s->libraryEntries();
    CHECK(list[0].series.empty() && list[0].seriesIndex == 0);
    CHECK(!s->setLibraryDetails(9999, "x", "y", "", 0));
    // An older row (series never read) is filled in once, by the copy's path; a row that was read or edited is not.
    std::string old = "2222222222222222";
    {
      sqlite3* raw = nullptr;
      CHECK(sqlite3_open(db.string().c_str(), &raw) == SQLITE_OK);
      CHECK(sqlite3_exec(raw, "INSERT INTO library(hash, title, author, added) VALUES('2222222222222222','Old','Au',1)",
                         nullptr, nullptr, nullptr) == SQLITE_OK);
      sqlite3_close(raw);
    }
    CHECK(!s->fillLibrarySeries(s->bookFilePath("1111111111111111"), "Other", 3));  // already settled
    CHECK(s->fillLibrarySeries(s->bookFilePath(old), "Foundation", 2));
    CHECK(!s->fillLibrarySeries(s->bookFilePath(old), "Changed", 9));               // only once
    CHECK(!s->fillLibrarySeries("/elsewhere/" + old + ".epub", "X", 1));            // not a library copy
    bool seen = false;
    for (auto& e : s->libraryEntries())
      if (e.hash == old) seen = e.series == "Foundation" && e.seriesIndex == 2;
    CHECK(seen);
  }

  fs::remove_all(dir);
  std::puts("store ok");
  return 0;
}
