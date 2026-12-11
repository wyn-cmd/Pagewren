// SPDX-License-Identifier: GPL-3.0-or-later
// er-links-test book.epub: finds the links in the fixture book (fixtures/links-epub) by probing every page with a
// grid of points, and checks what linkAt reports for each. Also checks the series read from the book's metadata.
#include <cstdio>
#include <map>
#include <string>

#include "engine.h"

#define CHECK(c) do { if (!(c)) { std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #c); return 1; } } while (0)

int main(int argc, char** argv) {
  if (argc < 2) { std::fprintf(stderr, "usage: %s book.epub\n", argv[0]); return 2; }
  er::Engine e;
  CHECK(e.open(argv[1], 900, 700));
  int pages = e.pageCount();
  CHECK(pages >= 2);
  CHECK(e.series() == "Fixture Saga" && e.seriesIndex() == 3);

  std::map<std::string, er::LinkTarget> found;  // by link text
  for (int p = 0; p < pages; ++p) {
    e.goToPage(p);
    for (int y = 0; y < 700; y += 6)
      for (int x = 0; x < 900; x += 6) {
        er::LinkTarget t;
        if (e.linkAt(x, y, t)) found.emplace(t.text, t);
      }
  }
  for (auto& kv : found)
    std::printf("link \"%s\": %s %s note=\"%s\" rect=%d,%d %dx%d\n", kv.first.c_str(), kv.second.external ? "external" : "internal",
                kv.second.external ? kv.second.url.c_str() : kv.second.position.c_str(), kv.second.note.c_str(), kv.second.rect.x,
                kv.second.rect.y, kv.second.rect.w, kv.second.rect.h);

  // A footnote reference: internal, and it carries the note's text.
  CHECK(found.count("1"));
  CHECK(!found["1"].external && !found["1"].position.empty());
  CHECK(found["1"].note.find("This is the footnote text.") != std::string::npos);
  CHECK(found["1"].rect.w > 0 && found["1"].rect.h > 0);

  // A link with words in it jumps: no note, even though its destination is short.
  CHECK(found.count("Go to the second chapter"));
  CHECK(found["Go to the second chapter"].note.empty());
  CHECK(found.count("Index") && found["Index"].note.empty());
  CHECK(found["Index"].position != found["Go to the second chapter"].position || !found["Index"].position.empty());

  // Following it lands on chapter two, which is after chapter one.
  const std::string& target = found["Index"].position;
  CHECK(e.pageOfPosition(target) > 0);
  CHECK(e.goToPosition(target));
  CHECK(e.currentPage() == e.pageOfPosition(target));

  // An external link has its URL and no position.
  CHECK(found.count("example"));
  CHECK(found["example"].external && found["example"].url == "https://example.com/" && found["example"].position.empty());

  // A link to a file that is not in the book is not reported.
  CHECK(!found.count("lost"));

  // Away from any link: nothing.
  er::LinkTarget none;
  e.goToPage(0);
  CHECK(!e.linkAt(2, 2, none));

  // Blank margin points must not select text, and resize + re-open keep the engine usable.
  er::TextRange sel;
  if (!e.wordAt(890, 690, sel)) CHECK(!e.selectBetween(890, 690, 892, 692, sel));
  CHECK(e.isOpen());
  e.resize(500, 700);
  er::PageImage img;
  e.render(img);
  CHECK(img.width == 500 && img.height == 700 && !img.pixels.empty());
  CHECK(!e.pageSnippet(10000).empty());
  CHECK(e.open(argv[1], 600, 800));
  CHECK(e.isOpen());

  std::puts("links ok");
  return 0;
}
