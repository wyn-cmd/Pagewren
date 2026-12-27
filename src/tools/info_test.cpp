// SPDX-License-Identifier: GPL-3.0-or-later
// er-info-test book.epub nospine.epub checks that metadata-only readInfo agrees with a full open, with the same title and author for a good book and no book at all when the spine is empty.
#include <cstdio>

#include "engine.h"

#define CHECK(c) do { if (!(c)) { std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #c); return 1; } } while (0)

int main(int argc, char** argv) {
  if (argc < 3) { std::fprintf(stderr, "usage: %s book.epub nospine.epub\n", argv[0]); return 2; }
  er::BookInfo info;
  er::Engine full;
  CHECK(full.open(argv[1], 600, 800));
  CHECK(er::Engine::readInfo(argv[1], 100, 150, info));
  CHECK(!info.title.empty());
  CHECK(info.title == full.title());
  CHECK(info.author == full.author());

  er::Engine none;
  CHECK(!none.open(argv[2], 600, 800));
  CHECK(!er::Engine::readInfo(argv[2], 100, 150, info));
  std::puts("info ok");
  return 0;
}
