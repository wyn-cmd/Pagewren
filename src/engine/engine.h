// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Public engine interface. Must not expose crengine types.
//
// Threading: an Engine may be used from one thread at a time, and may move between threads
// (open on a worker, then use on the UI thread). crengine's font manager is process-global, so
// every call also takes a process-wide lock: a long layout in one window delays calls from others.
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace er {

// One rendered page: 32-bit pixels, little-endian B,G,R,X (cairo RGB24 / GDK B8G8R8X8).
struct PageImage {
  int width = 0, height = 0, stride = 0;
  std::vector<uint8_t> pixels;
};

// One table-of-contents entry. level is 0 for top-level chapters.
struct TocEntry {
  std::string title;
  int level = 0;
  int page = 0;          // 0-based page in the current layout; changes when the layout changes
  std::string position;  // pass to goToPosition()
};

struct EngineSettings {
  std::string fontFamily = "Liberation Serif";  // falls back to fontconfig "serif"
  int fontSizePx = 22;
  int marginPx = 48;
  uint32_t textColor = 0x000000;        // 0xRRGGBB
  uint32_t backgroundColor = 0xFFFFFF;  // 0xRRGGBB
  int lineSpacingPct = 100;             // 100..200
  bool forceFont = false;               // true: fontFamily overrides fonts set by the book's own CSS
  bool justify = false;                 // true forces justified paragraphs; false leaves the book's own alignment
  bool spread = false;                  // true: two facing pages in the w x h viewport (a book spread); pages count singly
  bool hyphenate = true;                // true: words may break at line ends (the book's language dictionary); false: never
};

// A pixel rectangle in page-image coordinates.
struct Rect {
  int x = 0, y = 0, w = 0, h = 0;
};

// A passage of text: two engine position strings (start before end) and the text between them.
struct TextRange {
  std::string start, end, text;
};

// A link under a point on the page. An internal link has a position (pass it to goToPosition); an external one
// has a URL. note holds the text at the destination of an internal link that looks like a footnote reference
// (a short marker such as "1", "[2]" or "*" pointing at a short passage), so the UI can show it without leaving the page.
struct LinkTarget {
  bool external = false;
  std::string url;       // external links
  std::string position;  // internal links
  std::string text;      // the link's own text
  std::string note;      // footnote text; empty when the link is not a note reference
  Rect rect;             // where the link is on the page (page-image pixels)
};

// Title, author and cover thumbnail of a book, read without laying the book out.
struct BookInfo {
  std::string title, author;
  std::string series;       // empty if the book names none
  double seriesIndex = 0;   // position in the series; 0 if unknown
  bool hasCover = false;
  PageImage cover;  // fitted inside the requested box, aspect ratio kept
};

class Engine {
 public:
  Engine();
  ~Engine();
  Engine(const Engine&) = delete;
  Engine& operator=(const Engine&) = delete;

  // Open an EPUB and lay it out for a viewport of w x h pixels.
  bool open(const std::string& path, int w, int h, const EngineSettings& s = {});
  bool isOpen() const;

  // Re-layout for a new viewport (layout is lazy: cost is paid on the next query/render).
  void resize(int w, int h);

  // Change viewport and every text setting together (font, size, margin, spacing, justification,
  // colours), lay out now, and stay at the same place in the text. Whole-book layout: seconds on
  // very large books, so call it off the UI thread. Does nothing if nothing changed.
  void apply(int w, int h, const EngineSettings& s);

  int pageCount();    // triggers layout if needed
  int currentPage();  // 0-based
  bool nextPage();    // false at the end
  bool prevPage();    // false at the start
  void render(PageImage& out);  // current page

  // Position as an opaque string that stays valid across re-layouts (unlike a page number).
  std::string position();
  bool goToPosition(const std::string& position);  // false if the string is not valid for this book
  void goToPage(int page);                         // clamped to the valid range

  // Page (0-based, in the current layout) holding a position string, or -1 if it is not valid.
  int pageOfPosition(const std::string& position);
  // First words of the current page, whitespace collapsed, at most maxChars characters (UTF-8 safe).
  std::string pageSnippet(int maxChars);

  std::vector<TocEntry> toc();  // empty if the book has no table of contents

  // ---- text selection (points are in page-image pixels, as rendered) ----
  // The words between two points on the visible page or spread, grown to whole words. The points may
  // be given in either order. False if neither point is over text.
  bool selectBetween(int x1, int y1, int x2, int y2, TextRange& out);
  // The word under a point. False if the point is not over text.
  bool wordAt(int x, int y, TextRange& out);
  // One rectangle per line for the part of a range that is on the visible page or spread. Empty if the
  // range is not visible or the positions are not valid for this book.
  std::vector<Rect> rangeRects(const std::string& start, const std::string& end);
  // Page (0-based, current layout) holding the start of a range, or -1 if invalid.
  int pageOfRange(const std::string& start, const std::string& end);
  // The next occurrence of `pattern` after position `from` (the previous one before it when forward is
  // false), searching the whole book in document order. An empty `from` starts at the beginning of the book
  // (the end, when backward). Matches may cross inline markup within a block. False if there is none. Whole-book
  // work: a search with no match reads the rest of the book.
  bool findText(const std::string& pattern, const std::string& from, bool forward, bool caseInsensitive, TextRange& out);
  // Moves one end of a range to the word under a point: the result runs from that word to `fixed`, in whichever
  // order they fall. False if the point is not over text or `fixed` is not a valid position for this book.
  bool rangeToPoint(const std::string& fixed, int x, int y, TextRange& out);

  // The link under a point on the visible page or spread (page-image pixels, as rendered). False if there is none,
  // or an internal link whose destination is not in the book.
  bool linkAt(int x, int y, LinkTarget& out);

  std::string title() const;
  std::string author() const;
  std::string series() const;   // empty if the book names none
  double seriesIndex() const;   // 0 if unknown
  bool isImageOnly() const;     // true for comics and books with no visible text

  // Reads metadata and a cover thumbnail (at most thumbW x thumbH pixels) from an EPUB. Returns false if the file cannot be opened as a book. For an EPUB only the package file and the cover are read, not the chapters, while other formats are parsed in full. Still call it off the UI thread.
  static bool readInfo(const std::string& path, int thumbW, int thumbH, BookInfo& out);

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace er
