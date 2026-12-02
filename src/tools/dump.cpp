// SPDX-License-Identifier: GPL-3.0-or-later
// er-dump book.epub page out.png [width height fontpx]
// Renders one page (1-based) to a PNG and prints layout/render timings. For tests and benchmarks.
#include <cairo.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>

#include "engine.h"

using Clock = std::chrono::steady_clock;
static double ms(Clock::time_point t) { return std::chrono::duration<double, std::milli>(Clock::now() - t).count(); }

int main(int argc, char** argv) {
  if (argc < 4) {
    std::fprintf(stderr, "usage: %s book.epub page out.png [w h fontpx]\n", argv[0]);
    return 2;
  }
  int page = std::atoi(argv[2]);
  int w = argc > 4 ? std::atoi(argv[4]) : 900, h = argc > 5 ? std::atoi(argv[5]) : 700;
  er::EngineSettings s;
  if (argc > 6) s.fontSizePx = std::atoi(argv[6]);
  s.spread = std::getenv("ER_SPREAD") != nullptr;  // two facing pages
  er::Engine e;
  auto t = Clock::now();
  if (!e.open(argv[1], w, h, s)) { std::fprintf(stderr, "open failed\n"); return 1; }
  std::printf("open: %.1f ms\n", ms(t));
  t = Clock::now();
  int pages = e.pageCount();
  std::printf("layout (whole book, first query): %.1f ms, %d pages\n", ms(t), pages);
  std::printf("title: %s | author: %s\n", e.title().c_str(), e.author().c_str());
  for (int i = 1; i < page && e.nextPage(); ++i) {}
  er::PageImage img;
  t = Clock::now();
  e.render(img);
  std::printf("render page %d: %.1f ms\n", e.currentPage() + 1, ms(t));
  cairo_surface_t* surf = cairo_image_surface_create_for_data(img.pixels.data(), CAIRO_FORMAT_RGB24, img.width, img.height, img.stride);
  cairo_status_t st = cairo_surface_write_to_png(surf, argv[3]);
  cairo_surface_destroy(surf);
  return st == CAIRO_STATUS_SUCCESS ? 0 : 1;
}
