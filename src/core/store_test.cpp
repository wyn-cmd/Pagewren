// SPDX-License-Identifier: GPL-3.0-or-later
#include <cstdio>
#include <cstdlib>
#include <filesystem>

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
  fs::remove_all(dir);
  std::puts("store ok");
  return 0;
}
