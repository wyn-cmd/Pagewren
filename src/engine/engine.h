// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Public engine interface. Must not expose crengine types.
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

struct EngineSettings {
  std::string fontFamily = "Liberation Serif";  // falls back to fontconfig "serif"
  int fontSizePx = 22;
  int marginPx = 48;
  uint32_t textColor = 0x000000;        // 0xRRGGBB
  uint32_t backgroundColor = 0xFFFFFF;  // 0xRRGGBB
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

  int pageCount();    // triggers layout if needed
  int currentPage();  // 0-based
  bool nextPage();    // false at the end
  bool prevPage();    // false at the start
  void render(PageImage& out);  // current page

  std::string title() const;
  std::string author() const;

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace er
