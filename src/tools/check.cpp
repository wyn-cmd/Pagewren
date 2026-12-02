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
