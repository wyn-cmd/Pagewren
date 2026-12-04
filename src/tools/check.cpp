// SPDX-License-Identifier: GPL-3.0-or-later
// er-check book.epub: exercises position save/restore, re-layout stability and the TOC. Exit 0 = pass.
#include <cstdio>
#include <cstdlib>

#include "engine.h"

#define CHECK(c) do { if (!(c)) { std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #c); return 1; } } while (0)

int main(int argc, char** argv) {
  if (argc < 2) { std::fprintf(stderr, "usage: %s book.epub\n", argv[0]); return 2; }
  er::EngineSettings s;
  er::Engine e;
  CHECK(e.open(argv[1], 900, 700, s));
  int pages = e.pageCount();
  CHECK(pages > 3);

  // Position round trip: a fresh engine restores the same page from the saved string.
  e.goToPage(pages / 2);
  int page = e.currentPage();
  std::string pos = e.position();
  CHECK(!pos.empty());
  CHECK(e.pageOfPosition(pos) == page);  // bookmarks rely on this
  CHECK(e.pageOfPosition("/not/a/valid/pointer[99]") == -1);
  std::string snip = e.pageSnippet(60);
  std::printf("snippet: %s\n", snip.c_str());
  CHECK(snip.size() <= 60 * 4 + 3);  // characters, not bytes; may be empty on an image-only page
  er::Engine e2;
  CHECK(e2.open(argv[1], 900, 700, s));
  CHECK(e2.goToPosition(pos));
  CHECK(e2.currentPage() == page);
  CHECK(!e2.goToPosition("/not/a/valid/pointer[99]"));

  // Re-layout at a larger size keeps us in the same place in the text (page number changes).
  er::EngineSettings big = s;
  big.fontSizePx += 8;
  e.apply(900, 700, big);
  int pages2 = e.pageCount();
  CHECK(pages2 > pages);
  int landed = e.currentPage();
  std::printf("pages %d -> %d, page %d -> %d\n", pages, pages2, page + 1, landed + 1);
  // The text we were reading must be on the page we landed on (page density varies, so compare text, not ratios).
  CHECK(e.goToPosition(pos));
  CHECK(e.currentPage() == landed);

  auto toc = e.toc();
  std::printf("toc entries: %zu\n", toc.size());
  for (size_t i = 0; i < toc.size() && i < 5; ++i)
    std::printf("  [L%d p%d] %s | %s\n", toc[i].level, toc[i].page + 1, toc[i].title.c_str(), toc[i].position.c_str());
  if (!toc.empty()) {
    const auto& t = toc[toc.size() / 2];
    CHECK(e.goToPosition(t.position));
    std::printf("jump to \"%s\": page %d (toc said %d)\n", t.title.c_str(), e.currentPage() + 1, t.page + 1);
    CHECK(std::abs(e.currentPage() - t.page) <= 1);
  }
  // Theme colours, line spacing and justification re-lay out in place and keep the position.
  CHECK(e.goToPosition(pos));
  er::EngineSettings dark = big;
  dark.textColor = 0xE0E0E0;
  dark.backgroundColor = 0x101010;
  dark.lineSpacingPct = 150;
  dark.justify = true;
  e.apply(900, 700, dark);
  CHECK(e.pageCount() > pages2);  // more line spacing means more pages
  er::PageImage img;
  e.render(img);
  CHECK(img.width == 900 && img.height == 700);
  if (img.pixels[0] != 0x10) std::fprintf(stderr, "pixel0 BGR = %02x %02x %02x\n", img.pixels[0], img.pixels[1], img.pixels[2]);
  CHECK(img.pixels[0] == 0x10);  // top-left pixel is the dark background (B channel)
  CHECK(e.goToPosition(pos));
  std::printf("dark theme: %d pages\n", e.pageCount());
  er::EngineSettings mono = big;
  mono.fontFamily = "monospace";
  mono.forceFont = true;
  e.apply(900, 700, mono);
  CHECK(e.pageCount() != pages2);  // a different font lays out differently
  CHECK(e.goToPosition(pos));
  e.apply(900, 700, big);
  pages2 = e.pageCount();
  e.goToPage(-5);  // the first goToPage after a re-layout must not be swallowed
  CHECK(e.currentPage() == 0);
  e.goToPage(1 << 30);
  CHECK(e.currentPage() == pages2 - 1);
  // Text selection: pick two points on a page of text, get whole words back, and the range's rectangles
  // land on the page. The same range, saved as strings, still resolves after a re-layout.
  {
    er::PageImage pg;
    er::TextRange sel;
    bool found = false;
    int px = 0, py = 0;
    // The middle of a book can be an image or a blank page: scan forward to one with text.
    for (int p = pages2 / 2; p < pages2 && p < pages2 / 2 + 60 && !found; ++p) {
      e.goToPage(p);
      for (int y = 100; y < 640 && !found; y += 16)
        for (int x = 100; x < 800 && !found; x += 20)
          if (e.wordAt(x, y, sel)) { found = true; px = x; py = y; }
    }
    CHECK(found);
    e.render(pg);
    CHECK(sel.text.find(' ') == std::string::npos);  // one word
    er::TextRange span, rev, one;
    CHECK(e.selectBetween(px, py, px, py, one));  // a click without a drag is the word itself
    CHECK(one.start == sel.start && one.end == sel.end && one.text == sel.text);
    // Drag to a second point that is over text (a picture book may have none near the first word).
    span = one;
    int usedDy = 0;
    for (int dy = 60; dy >= 0; dy -= 20) {
      er::TextRange t;
      if (e.selectBetween(px, py, px + 300, py + dy, t) && t.text.size() > one.text.size()) { span = t; usedDy = dy; break; }
    }
    if (span.text.size() > one.text.size()) {  // the same two points in the other order give the same range
      CHECK(e.selectBetween(px + 300, py + usedDy, px, py, rev));
      CHECK(rev.start == span.start && rev.end == span.end && rev.text == span.text);
    }
    CHECK(span.text.size() >= sel.text.size());  // a drag from a word into a margin may select just that word
    std::printf("selection: \"%s\"\n", span.text.c_str());
    auto rects = e.rangeRects(span.start, span.end);
    CHECK(!rects.empty());
    for (auto& r : rects) CHECK(r.x >= 0 && r.y >= 0 && r.w > 0 && r.h > 0 && r.x + r.w <= pg.width + 1 && r.y + r.h <= pg.height + 1);
    CHECK(e.pageOfRange(span.start, span.end) == e.currentPage());
    CHECK(e.rangeRects("/not/valid[1]", "/not/valid[2]").empty());
    e.wordAt(-50, -50, sel);  // off the page: must not crash
    // After a re-layout (bigger text) the saved range still has rectangles once we go to it.
    er::EngineSettings bigger = big;
    bigger.fontSizePx = big.fontSizePx + 6;
    e.apply(900, 700, bigger);
    CHECK(e.goToPosition(span.start));
    CHECK(!e.rangeRects(span.start, span.end).empty());
    e.apply(900, 700, big);
    CHECK(e.goToPosition(pos));
    pages2 = e.pageCount();
  }
  // Two-page spread: a turn moves a whole spread, position survives the switch both ways.
  {
    er::EngineSettings two = big;
    two.spread = true;
    CHECK(e.goToPosition(pos));
    e.apply(1600, 700, two);
    int spreadPages = e.pageCount();
    int p0 = e.currentPage();
    CHECK(p0 % 2 == 0);  // a spread starts on an even page, so facing pages never straddle chapters oddly
    {  // the first page sits on the right: the spread at the start has a blank left page
      e.goToPage(0);
      CHECK(e.currentPage() == 0 && e.pageSnippet(40).empty());
      CHECK(e.goToPosition(pos));
    }
    CHECK(e.nextPage());
    int p1 = e.currentPage();
    std::printf("spread: %d pages, turn %d -> %d\n", spreadPages, p0, p1);
    CHECK(p1 == p0 + 2);
    CHECK(e.prevPage() && e.currentPage() == p0);
    {  // selection works on the right-hand page of a spread, and its rectangles land on that half
      er::TextRange w;
      bool got = false;
      int start = e.currentPage();
      for (int p = start; p < spreadPages && p < start + 80 && !got; p += 2) {
        e.goToPage(p);
        for (int y = 100; y < 640 && !got; y += 16)
          for (int x = 1000; x < 1500 && !got; x += 20) got = e.wordAt(x, y, w);
      }
      CHECK(got);
      auto rr = e.rangeRects(w.start, w.end);
      CHECK(!rr.empty() && rr[0].x > 700);  // right half of a 1600 px spread (the page text starts after the margin)
      e.goToPage(start);
      CHECK(e.currentPage() == p0);
    }
    e.goToPage(1 << 30);
    CHECK(e.currentPage() >= spreadPages - 2);
    CHECK(e.goToPosition(pos));
    int back = e.pageOfPosition(pos);
    CHECK(back == e.currentPage() || back == e.currentPage() + 1);  // the spot is on one of the two pages
    e.apply(900, 700, big);  // back to single
    CHECK(e.goToPosition(pos));
    pages2 = e.pageCount();
  }
  // Metadata and cover thumbnail without layout.
  er::BookInfo info;
  CHECK(er::Engine::readInfo(argv[1], 300, 450, info));
  std::printf("info: \"%s\" by \"%s\", cover %s", info.title.c_str(), info.author.c_str(), info.hasCover ? "" : "none\n");
  if (info.hasCover) {
    CHECK(info.cover.width > 0 && info.cover.width <= 300 && info.cover.height > 0 && info.cover.height <= 450);
    CHECK(info.cover.pixels.size() == size_t(info.cover.stride) * info.cover.height);
    std::printf("%dx%d\n", info.cover.width, info.cover.height);
  }
  std::puts("engine ok");
  return 0;
}
