// SPDX-License-Identifier: GPL-3.0-or-later
#include <cstdio>

#include "export.h"

#define CHECK(c) do { if (!(c)) { std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); return 1; } } while (0)

int main() {
  using er::ExportItem;
  // No items: a heading and the counts, nothing else.
  CHECK(er::highlightsMarkdown("Dune", "", {}) == "# Dune\n\n0 highlights, 0 notes\n\n");

  std::vector<ExportItem> items = {
      {"Chapter 1", "It was a dark night.", ""},
      {"Chapter 1", "Second line one\nline two", "My note"},
      {"", "Between chapters", ""},
      {"Chapter 2", "Last one", "  "},
  };
  std::string md = er::highlightsMarkdown(" Dune ", "Frank Herbert", items);
  CHECK(md.rfind("# Dune\n\n*Frank Herbert*\n\n4 highlights, 1 note\n\n", 0) == 0);
  CHECK(md.find("## Chapter 1\n\n> It was a dark night.\n\n> Second line one\n> line two\n\nMy note\n\n") != std::string::npos);
  CHECK(md.find("## Chapter 2\n\n> Last one\n\n") != std::string::npos);
  // A chapter heading appears once for consecutive items, and an item without a chapter adds no heading.
  CHECK(md.find("## Chapter 1", md.find("## Chapter 1") + 1) == std::string::npos);
  CHECK(md.find("> Between chapters") != std::string::npos);
  CHECK(md.find("> Between chapters") < md.find("## Chapter 2"));

  CHECK(er::highlightsMarkdown("", "", {}).rfind("# Highlights", 0) == 0);

  CHECK(er::highlightsFileName("Dune") == "Dune.md");
  CHECK(er::highlightsFileName("A/B: C?") == "A_B_ C_.md");
  CHECK(er::highlightsFileName("") == "highlights.md");
  CHECK(er::highlightsFileName("..hidden") == "highlights..hidden.md");
  CHECK(er::highlightsFileName("Ends with dots...") == "Ends with dots.md");
  std::string longName(200, 'a');
  CHECK(er::highlightsFileName(longName).size() == 80 + 3);
  std::string utf8;
  for (int i = 0; i < 60; ++i) utf8 += "\xC3\xA9";  // 120 bytes of e-acute
  std::string cut = er::highlightsFileName(utf8);
  CHECK(cut.size() % 2 == 1 && cut.size() <= 83);  // whole characters plus ".md"

  std::puts("export ok");
  return 0;
}
