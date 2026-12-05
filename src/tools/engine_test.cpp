// SPDX-License-Identifier: GPL-3.0-or-later
// Text search and range helpers against a real book: er-engine-test BOOK.
#include <chrono>
#include <cstdio>
#include <string>

#include "engine.h"

namespace {

int failures = 0;

void check(bool ok, const char* what) {
  std::printf("%s  %s\n", ok ? "ok  " : "FAIL", what);
  if (!ok) ++failures;
}

// A point just inside the left edge of a rectangle, at its vertical middle.
bool pointIn(const er::Rect& r, int& x, int& y) {
  x = r.x + 2;
  y = r.y + r.h / 2;
  return r.w > 4;
}

}  // namespace

int main(int argc, char** argv) {
  if (argc < 2) {
    std::fprintf(stderr, "usage: er-engine-test BOOK\n");
    return 2;
  }
  er::Engine e;
  if (!e.open(argv[1], 800, 1000)) {
    std::fprintf(stderr, "could not open %s\n", argv[1]);
    return 1;
  }

  er::TextRange first, second, previous, none;
  check(e.findText("Elizabeth", "", true, false, first), "forward from the start finds a match");
  check(!first.text.empty() && first.start != first.end, "the match has a range and text");
  check(e.findText("Elizabeth", first.end, true, false, second), "forward from the end of a match finds the next one");
  check(second.start != first.start, "the next match is a different place");
  check(e.findText("Elizabeth", second.start, false, false, previous) && previous.start == first.start,
        "backward from the second match finds the first");
  check(e.findText("Elizabeth", "", false, false, none) && none.start != first.start,
        "backward from the end of the book finds a match (the last one, not the first)");
  check(e.findText("ELIZABETH", "", true, true, none) && none.start == first.start,
        "case-insensitive search matches regardless of case");
  check(!e.findText("ELIZABETH", "", true, false, none), "case-sensitive search does not match other case");
  check(!e.findText("qzxvjwkpzq", "", true, false, none), "absent text finds nothing");
  check(!e.findText("", "", true, false, none), "empty pattern finds nothing");

  // rangeToPoint: keep the match end fixed and move the start to a word under a point.
  check(e.goToPosition(first.start), "go to the first match");
  auto rects = e.rangeRects(first.start, first.end);
  int x = 0, y = 0;
  if (!rects.empty() && pointIn(rects[0], x, y)) {
    er::TextRange moved;
    bool okp = e.rangeToPoint(first.end, x, y, moved);
    check(okp, "a point over the match resolves to a range");
    // crengine counts trailing punctuation as part of a word ("Elizabeth,"), as the selection code does.
    check(moved.start == first.start, "the range starts at the word under the point");
    check(moved.text.rfind(first.text, 0) == 0 && moved.text.size() >= first.text.size(),
          "the range covers the matched word and at least the fixed end");
  } else {
    check(false, "the first match has a visible rectangle");
  }

  // A point before the fixed position: the range still runs from the word under the point to the fixed end.
  if (!rects.empty() && pointIn(rects[0], x, y)) {
    er::TextRange before;
    check(e.rangeToPoint(second.start, x, y, before) && before.start == first.start && before.end == second.start,
          "a point before the fixed position covers the words between them");
  }

  // Timing: a rare word that is never found reads the whole book.
  if (argc > 2) {
    auto t0 = std::chrono::steady_clock::now();
    bool found = e.findText(argv[2], "", true, true, none);
    auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
    std::printf("info  search for \"%s\": %s in %lld ms\n", argv[2], found ? "found" : "not found", (long long)ms);
  }

  std::printf("%d failure(s)\n", failures);
  return failures ? 1 : 0;
}
