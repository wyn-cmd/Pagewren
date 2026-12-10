// SPDX-License-Identifier: GPL-3.0-or-later
// er-series-test book.epub "series name" index: checks the series and number the engine and readInfo report.
// An empty name means the book has none (the index is then ignored).
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>

#include "engine.h"

#define CHECK(c) do { if (!(c)) { std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #c); return 1; } } while (0)

int main(int argc, char** argv) {
  if (argc < 4) { std::fprintf(stderr, "usage: %s book.epub series index\n", argv[0]); return 2; }
  std::string series = argv[2];
  double index = series.empty() ? 0 : std::atof(argv[3]);

  er::Engine e;
  CHECK(e.open(argv[1], 600, 800));
  std::printf("series \"%s\" #%g\n", e.series().c_str(), e.seriesIndex());
  CHECK(e.series() == series);
  CHECK(std::fabs(e.seriesIndex() - index) < 1e-9);

  er::BookInfo info;  // what the library import reads
  CHECK(er::Engine::readInfo(argv[1], 100, 150, info));
  CHECK(info.series == series);
  CHECK(std::fabs(info.seriesIndex - index) < 1e-9);
  std::puts("series ok");
  return 0;
}
