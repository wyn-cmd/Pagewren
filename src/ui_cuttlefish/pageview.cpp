// SPDX-License-Identifier: GPL-3.0-or-later
#include "pageview.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>

#include "prefs.h"
#include "ui/painter.h"
#include "ui/window.h"

namespace ui = cutefish::ui;

namespace {

constexpr uint32_t kHighlightColors[4] = {
    0x55F9E27D,  // warm yellow
    0x5598E2A6,  // green
    0x5596C8F9,  // blue
    0x55F9A8B8,  // rose
};

ui::Color colorForHighlight(int idx) {
  return ui::Color::fromArgb(kHighlightColors[std::clamp(idx, 0, 3)]);
}

double easeOutCubic(double t) {
  double inv = 1.0 - std::clamp(t, 0.0, 1.0);
  return 1.0 - inv * inv * inv;
}

}  // namespace

PageView::PageView() {
  m_animTimer.setInterval(std::chrono::milliseconds(16));
  m_animTimer.setSingleShot(false);
  m_animTimer.onTimeout = [this] { tickAnim(); };

  m_resizeTimer.setInterval(std::chrono::milliseconds(120));
  m_resizeTimer.setSingleShot(true);
  m_resizeTimer.onTimeout = [this] {
    if (onSizeSettled) onSizeSettled();
  };
}

PageView::~PageView() = default;

ui::Image PageView::toUiImage(const er::PageImage& img) {
  if (img.width <= 0 || img.height <= 0 || img.pixels.empty()) return {};
  ui::Image out(img.width, img.height);
  uint32_t* dst = out.bits();
  const int w = img.width;
  const int h = img.height;
  for (int y = 0; y < h; ++y) {
    const uint32_t* srcRow = reinterpret_cast<const uint32_t*>(img.pixels.data() + size_t(y) * size_t(img.stride));
    uint32_t* dstRow = dst + size_t(y) * size_t(w);
    for (int x = 0; x < w; ++x) dstRow[x] = srcRow[x] | 0xFF000000u;
  }
  return out;
}

PageView::EdgePalette PageView::sampleEdges(const ui::Image& img, uint32_t engineBg, uint32_t fallback,
                                             ui::Rect* trimOut) {
  EdgePalette out{fallback, fallback, fallback, fallback, fallback};
  if (img.isNull()) return out;
  const int w = img.width();
  const int h = img.height();
  const uint32_t* px = img.bits();
  const uint32_t bgRgb = engineBg & 0xFFFFFFu;
  const int br = int((bgRgb >> 16) & 0xFFu);
  const int bg = int((bgRgb >> 8) & 0xFFu);
  const int bb = int(bgRgb & 0xFFu);

  auto isBg = [&](int x, int y) {
    uint32_t c = px[size_t(y) * size_t(w) + size_t(x)];
    int r = int((c >> 16) & 0xFFu);
    int g = int((c >> 8) & 0xFFu);
    int b = int(c & 0xFFu);
    return std::abs(r - br) <= 10 && std::abs(g - bg) <= 10 && std::abs(b - bb) <= 10;
  };

  const int sx = std::max(1, w / 64);
  const int sy = std::max(1, h / 64);
  auto rowAllBg = [&](int y) {
    for (int x = 0; x < w; x += sx) if (!isBg(x, y)) return false;
    return true;
  };
  auto colAllBg = [&](int x, int y0, int y1) {
    for (int y = y0; y <= y1; y += sy) if (!isBg(x, y)) return false;
    return true;
  };

  int top = 0, bottom = h - 1, left = 0, right = w - 1;
  while (top < bottom && rowAllBg(top)) ++top;
  while (bottom > top && rowAllBg(bottom)) --bottom;
  while (left < right && colAllBg(left, top, bottom)) ++left;
  while (right > left && colAllBg(right, top, bottom)) --right;

  if (right - left < 16 || bottom - top < 16) {
    left = 0;
    top = 0;
    right = w - 1;
    bottom = h - 1;
  }
  if (trimOut) *trimOut = {left, top, right - left + 1, bottom - top + 1};

  const int cw = right - left + 1;
  const int ch = bottom - top + 1;
  const int stepX = std::max(1, cw / 48);
  const int stepY = std::max(1, ch / 48);
  const int band = std::max(2, std::min(cw, ch) / 50);

  struct Accum {
    int count = 0;
    uint64_t r = 0, g = 0, b = 0;
    void add(uint32_t argb) {
      ++count;
      r += (argb >> 16) & 0xFFu;
      g += (argb >> 8) & 0xFFu;
      b += argb & 0xFFu;
    }
    uint32_t rgb(uint32_t fb) const {
      if (count == 0) return fb;
      return (uint32_t(r / uint64_t(count)) << 16) |
             (uint32_t(g / uint64_t(count)) << 8) |
             uint32_t(b / uint64_t(count));
    }
  };

  Accum aTop, aBot, aLeft, aRight;
  struct Bucket { int count = 0; uint64_t r = 0, g = 0, b = 0; };
  std::vector<Bucket> buckets(4096);

  auto addBucket = [&](uint32_t argb) {
    uint32_t r = (argb >> 16) & 0xFFu;
    uint32_t g = (argb >> 8) & 0xFFu;
    uint32_t b = argb & 0xFFu;
    auto& bk = buckets[((r >> 4) << 8) | ((g >> 4) << 4) | (b >> 4)];
    bk.count++;
    bk.r += r;
    bk.g += g;
    bk.b += b;
  };

  for (int x = left; x <= right; x += stepX) {
    for (int dy = 0; dy < band && top + dy <= bottom; ++dy) {
      uint32_t ct = px[size_t(top + dy) * size_t(w) + size_t(x)];
      uint32_t cb = px[size_t(bottom - dy) * size_t(w) + size_t(x)];
      aTop.add(ct);
      aBot.add(cb);
      addBucket(ct);
      addBucket(cb);
    }
  }
  for (int y = top + band; y <= bottom - band; y += stepY) {
    for (int dx = 0; dx < band && left + dx <= right; ++dx) {
      uint32_t cl = px[size_t(y) * size_t(w) + size_t(left + dx)];
      uint32_t cr = px[size_t(y) * size_t(w) + size_t(right - dx)];
      aLeft.add(cl);
      aRight.add(cr);
      addBucket(cl);
      addBucket(cr);
    }
  }

  const Bucket* best = nullptr;
  for (const auto& bk : buckets) {
    if (!best || bk.count > best->count) best = &bk;
  }
  out.dominant = (!best || best->count == 0)
                     ? fallback
                     : (uint32_t(best->r / uint64_t(best->count)) << 16) |
                           (uint32_t(best->g / uint64_t(best->count)) << 8) |
                           uint32_t(best->b / uint64_t(best->count));
  out.top = aTop.rgb(out.dominant);
  out.bottom = aBot.rgb(out.dominant);
  out.left = aLeft.rgb(out.dominant);
  out.right = aRight.rgb(out.dominant);
  return out;
}

void PageView::setPage(const er::PageImage& img, int direction, bool animate) {
  ui::Image next = toUiImage(img);
  if (m_borderless && !next.isNull()) {
    ui::Rect trim{};
    m_edges = sampleEdges(next, m_bg, m_bg, &trim);
    m_adaptiveBg = m_edges.dominant;
    // Crop out crengine's solid letterbox padding (top, bottom, left, right) so the comic artwork best-fits.
    if (trim.width > 0 && trim.height > 0 &&
        (trim.x > 0 || trim.y > 0 || trim.width < next.width() || trim.height < next.height())) {
      ui::Image cropped(trim.width, trim.height);
      const uint32_t* src = next.bits();
      uint32_t* dst = cropped.bits();
      const int sw = next.width();
      for (int y = 0; y < trim.height; ++y) {
        std::memcpy(dst + size_t(y) * size_t(trim.width),
                    src + size_t(trim.y + y) * size_t(sw) + size_t(trim.x),
                    size_t(trim.width) * 4);
      }
      next = std::move(cropped);
    }

    // Recolor any remaining uniform engine background strips along the top, bottom, sides, and center spread gutter so they blend seamlessly into m_adaptiveBg instead of showing raw m_bg bars.
    if (prefs().adaptiveComicBg && m_adaptiveBg != (m_bg & 0xFFFFFFu)) {
      const int nw = next.width();
      const int nh = next.height();
      uint32_t* px = next.bits();
      const int br = int((m_bg >> 16) & 0xFFu);
      const int bg = int((m_bg >> 8) & 0xFFu);
      const int bb = int(m_bg & 0xFFu);
      const uint32_t repl = 0xFF000000u | (m_adaptiveBg & 0xFFFFFFu);

      auto isBgPx = [&](uint32_t c) {
        return std::abs(int((c >> 16) & 0xFFu) - br) <= 10 &&
               std::abs(int((c >> 8) & 0xFFu) - bg) <= 10 &&
               std::abs(int(c & 0xFFu) - bb) <= 10;
      };
      auto colMostlyBg = [&](int x) {
        int hits = 0, total = 0;
        const int step = std::max(1, nh / 48);
        for (int y = 0; y < nh; y += step) {
          ++total;
          if (isBgPx(px[size_t(y) * size_t(nw) + size_t(x)])) ++hits;
        }
        return total > 0 && hits * 10 >= total * 9;
      };
      auto rowMostlyBg = [&](int y) {
        int hits = 0, total = 0;
        const int step = std::max(1, nw / 48);
        for (int x = 0; x < nw; x += step) {
          ++total;
          if (isBgPx(px[size_t(y) * size_t(nw) + size_t(x)])) ++hits;
        }
        return total > 0 && hits * 10 >= total * 9;
      };

      // Top and bottom strips (handles per-page vertical letterboxing).
      for (int y = 0; y < nh; ++y) {
        if (y < nh / 8 || y > nh - nh / 8) {
          if (rowMostlyBg(y)) {
            uint32_t* row = px + size_t(y) * size_t(nw);
            for (int x = 0; x < nw; ++x) if (isBgPx(row[x])) row[x] = repl;
          }
        }
      }
      // Left/right strips and center spread gutter band.
      const int midLo = nw / 2 - nw / 8;
      const int midHi = nw / 2 + nw / 8;
      for (int x = 0; x < nw; ++x) {
        bool inBand = (x < nw / 12) || (x > nw - nw / 12) || (m_spread && x >= midLo && x <= midHi);
        if (inBand && colMostlyBg(x)) {
          for (int y = 0; y < nh; ++y) {
            uint32_t& c = px[size_t(y) * size_t(nw) + size_t(x)];
            if (isBgPx(c)) c = repl;
          }
        }
      }
      // In spread mode, also recolor any shorter vertical bg gap above/below an uneven facing page.
      if (m_spread) {
        for (int y = 0; y < nh; ++y) {
          uint32_t* row = px + size_t(y) * size_t(nw);
          int x = 0;
          while (x < nw && isBgPx(row[x])) row[x++] = repl;
          x = nw - 1;
          while (x >= 0 && isBgPx(row[x])) row[x--] = repl;
          for (int cx = nw / 2; cx >= 0 && isBgPx(row[cx]); --cx) row[cx] = repl;
          for (int cx = nw / 2 + 1; cx < nw && isBgPx(row[cx]); ++cx) row[cx] = repl;
        }
      }
    }
  } else {
    m_edges = {m_bg, m_bg, m_bg, m_bg, m_bg};
    m_adaptiveBg = m_bg;
  }
  if (animate && direction != 0 && prefs_animations_on() && !m_current.isNull() && !next.isNull()) {
    m_previous = std::move(m_current);
    m_current = std::move(next);
    m_imgW = m_current.width();
    m_imgH = m_current.height();
    startAnim(direction);
  } else {
    m_animTimer.stop();
    m_animating = false;
    m_previous = {};
    m_current = std::move(next);
    m_imgW = m_current.width();
    m_imgH = m_current.height();
  }
  requestPaint();
}

void PageView::clear() {
  m_animTimer.stop();
  m_animating = false;
  m_current = {};
  m_previous = {};
  m_imgW = 0;
  m_imgH = 0;
  m_highlights.clear();
  m_selection.clear();
  m_search.clear();
  requestPaint();
}

void PageView::setSpread(bool spread, int) {
  if (m_spread != spread) {
    m_spread = spread;
    requestPaint();
  }
}

void PageView::setBorderless(bool borderless) {
  if (m_borderless != borderless) {
    m_borderless = borderless;
    if (m_borderless) {
      m_edges = sampleEdges(m_current, m_bg, m_bg);
      m_adaptiveBg = m_edges.dominant;
    } else {
      m_edges = {m_bg, m_bg, m_bg, m_bg, m_bg};
      m_adaptiveBg = m_bg;
    }
    requestPaint();
  }
}

void PageView::setBackgroundColor(uint32_t rgb) {
  m_bg = rgb;
  requestPaint();
}

void PageView::setBookmarked(bool left, bool right) {
  if (m_bmLeft != left || m_bmRight != right) {
    m_bmLeft = left;
    m_bmRight = right;
    requestPaint();
  }
}

void PageView::setHighlights(std::vector<HighlightOverlay> overlays) {
  m_highlights = std::move(overlays);
  requestPaint();
}

void PageView::setSelectionRects(std::vector<er::Rect> rects) {
  m_selection = std::move(rects);
  requestPaint();
}

void PageView::setSearchRects(std::vector<er::Rect> rects) {
  m_search = std::move(rects);
  requestPaint();
}

void PageView::startAnim(int direction) {
  m_animDir = direction >= 0 ? 1 : -1;
  m_animT = 0.0;
  m_animating = true;
  m_animTimer.start();
}

void PageView::tickAnim() {
  m_animT += 0.085;
  if (m_animT >= 1.0) {
    m_animT = 1.0;
    m_animating = false;
    m_previous = {};
    m_animTimer.stop();
  }
  requestPaint();
}

ui::RectF PageView::imageRect() const {
  ui::RectF r = localRect();
  if (m_current.isNull() || m_imgW <= 0 || m_imgH <= 0) return r;
  double scale = window() ? window()->scale() : 1.0;
  if (scale <= 0) scale = 1.0;
  double lw = double(m_imgW) / scale;
  double lh = double(m_imgH) / scale;
  double fit = std::min(r.width / lw, r.height / lh);
  // For comics and image-only books, always best-fit the screen (including scaling up when needed). Regular text books stay at 1:1 logical pixels unless shrinking is needed.
  if (m_borderless || fit < 1.0) {
    lw *= fit;
    lh *= fit;
  }
  return {(r.width - lw) * 0.5, (r.height - lh) * 0.5, lw, lh};
}

void PageView::toPageCoords(ui::PointF local, int& px, int& py) const {
  ui::RectF ir = imageRect();
  if (ir.width <= 0 || ir.height <= 0 || m_imgW <= 0 || m_imgH <= 0) {
    px = 0;
    py = 0;
    return;
  }
  double sx = double(m_imgW) / ir.width;
  double sy = double(m_imgH) / ir.height;
  px = std::clamp(int(std::lround((local.x - ir.x) * sx)), 0, std::max(0, m_imgW - 1));
  py = std::clamp(int(std::lround((local.y - ir.y) * sy)), 0, std::max(0, m_imgH - 1));
}

void PageView::layout() {
  double w = geometry().width;
  double h = geometry().height;
  if (std::abs(w - m_lastW) > 1.0 || std::abs(h - m_lastH) > 1.0) {
    m_lastW = w;
    m_lastH = h;
    if (w > 40 && h > 40) m_resizeTimer.start();
  }
}

void PageView::paint(ui::Painter& p) {
  ui::RectF r = localRect();
  uint32_t bg = (m_borderless && prefs().adaptiveComicBg && !m_current.isNull()) ? m_adaptiveBg : m_bg;
  if (m_borderless && prefs().adaptiveComicBg && !m_current.isNull()) {
    auto rgbDist = [](uint32_t a, uint32_t b) {
      int dr = int((a >> 16) & 0xFFu) - int((b >> 16) & 0xFFu);
      int dg = int((a >> 8) & 0xFFu) - int((b >> 8) & 0xFFu);
      int db = int(a & 0xFFu) - int(b & 0xFFu);
      return dr * dr + dg * dg + db * db;
    };
    int vd = rgbDist(m_edges.top, m_edges.bottom);
    int hd = rgbDist(m_edges.left, m_edges.right);
    if (vd > 180 || hd > 180) {
      ui::LinearGradient grad =
          vd >= hd
              ? ui::LinearGradient::vertical(r, ui::Color::rgb(m_edges.top), ui::Color::rgb(m_edges.bottom))
              : ui::LinearGradient{{r.x, r.y}, {r.right(), r.y},
                                   {{0, ui::Color::rgb(m_edges.left)}, {1, ui::Color::rgb(m_edges.right)}}};
      p.fillRoundedRect(r, 0, grad);
    } else {
      p.fillRect(r, ui::Color::rgb(bg));
    }
  } else {
    p.fillRect(r, ui::Color::rgb(bg));
  }
  if (m_current.isNull()) return;

  auto fitFor = [&](const ui::Image& img) -> ui::RectF {
    if (img.isNull()) return r;
    double scale = window() ? window()->scale() : 1.0;
    if (scale <= 0) scale = 1.0;
    double lw = double(img.width()) / scale;
    double lh = double(img.height()) / scale;
    double fit = std::min(r.width / lw, r.height / lh);
    if (m_borderless || fit < 1.0) {
      lw *= fit;
      lh *= fit;
    }
    return {(r.width - lw) * 0.5, (r.height - lh) * 0.5, lw, lh};
  };

  ui::RectF ir = imageRect();
  if (m_animating && !m_previous.isNull()) {
    ui::RectF prevIr = fitFor(m_previous);
    double e = easeOutCubic(m_animT);
    int style = prefs().turnStyle;
    p.save();
    p.clip(r);
    if (style == ER_TURN_FLIP) {
      double split = r.x + (m_animDir > 0 ? r.width * (1.0 - e) : r.width * e);
      p.drawImage(m_current, ir);
      p.save();
      if (m_animDir > 0) p.clip({r.x, r.y, std::max(0.0, split - r.x), r.height});
      else p.clip({split, r.y, std::max(0.0, r.x + r.width - split), r.height});
      p.fillRect(r, ui::Color::rgb(bg));
      p.drawImage(m_previous, prevIr);
      p.restore();
      ui::Color shadow = ui::Color::fromArgb(uint32_t(std::lround((1.0 - e) * 90.0)) << 24);
      p.fillRect({split - 4, r.y, 8, r.height}, shadow);
    } else {
      double dx = r.width * e * double(m_animDir);
      p.drawImage(m_previous, {prevIr.x - dx, prevIr.y, prevIr.width, prevIr.height});
      p.drawImage(m_current, {ir.x - dx + r.width * double(m_animDir), ir.y, ir.width, ir.height});
    }
    p.restore();
    return;
  }

  p.drawImage(m_current, ir);

  if (!m_borderless) {
    bool dark = ((m_bg >> 16) & 0xFF) < 128;
    ui::Color borderColor = ui::Color::fromArgb(dark ? 0x26FFFFFF : 0x1A000000);
    p.strokeRoundedRect(ir, 0, borderColor, 1);
  }

  if (m_spread && !m_borderless) {
    ui::Color spine = ui::Color::fromArgb(0x18000000);
    p.drawVerticalLine(ir.x + ir.width * 0.5, ir.y + 12, std::max(0.0, ir.height - 24), spine, 1);
  }

  double sx = m_imgW > 0 ? ir.width / double(m_imgW) : 1.0;
  double sy = m_imgH > 0 ? ir.height / double(m_imgH) : 1.0;

  for (const auto& ov : m_highlights) {
    ui::Color c = colorForHighlight(ov.color);
    for (const auto& rc : ov.rects) {
      p.fillRoundedRect({ir.x + rc.x * sx, ir.y + rc.y * sy, rc.w * sx, rc.h * sy}, 2, c);
    }
  }
  ui::Color searchColor = ui::Color::fromArgb(0x66FF9D42);
  for (const auto& rc : m_search) {
    p.fillRoundedRect({ir.x + rc.x * sx, ir.y + rc.y * sy, rc.w * sx, rc.h * sy}, 2, searchColor);
  }
  uint32_t accentRgb = prefs_accent_color() & 0xFFFFFFu;
  ui::Color selColor = ui::Color::fromArgb(0x44000000u | accentRgb);
  for (const auto& rc : m_selection) {
    p.fillRect({ir.x + rc.x * sx, ir.y + rc.y * sy, rc.w * sx, rc.h * sy}, selColor);
  }

  auto drawRibbon = [&](double rx) {
    ui::Color ribbon = ui::Color::rgb(prefs_accent_color());
    ui::Path path;
    path.moveTo(rx, ir.y);
    path.lineTo(rx + 12, ir.y);
    path.lineTo(rx + 12, ir.y + 22);
    path.lineTo(rx + 6, ir.y + 16);
    path.lineTo(rx, ir.y + 22);
    path.close();
    p.fillPath(path, ribbon);
  };
  if (m_bmLeft) {
    double rx = m_spread ? ir.x + ir.width * 0.5 - 28 : ir.x + ir.width - 28;
    drawRibbon(rx);
  }
  if (m_spread && m_bmRight) {
    drawRibbon(ir.x + ir.width - 28);
  }
}

ui::CursorShape PageView::cursorShape() const {
  return m_dragging ? ui::CursorShape::Text : ui::CursorShape::Default;
}

void PageView::pointerPress(const ui::PointerEvent& event) {
  setFocus(ui::FocusReason::Mouse);
  int px = 0, py = 0;
  toPageCoords(event.position, px, py);
  if (event.button == ui::MouseButton::Right) {
    if (onContextMenu) onContextMenu(event.position, px, py);
    return;
  }
  if (event.button == ui::MouseButton::Left) {
    m_pressing = true;
    m_dragging = false;
    m_pressPos = event.position;
    m_pressPx = px;
    m_pressPy = py;
  }
}

void PageView::pointerMove(const ui::PointerEvent& event) {
  if (!m_pressing) return;
  double dx = event.position.x - m_pressPos.x;
  double dy = event.position.y - m_pressPos.y;
  if (!m_dragging && std::hypot(dx, dy) >= 6.0) {
    m_dragging = true;
  }
  if (m_dragging && onSelectDrag) {
    int px = 0, py = 0;
    toPageCoords(event.position, px, py);
    onSelectDrag(m_pressPx, m_pressPy, px, py, false);
  }
}

void PageView::pointerRelease(const ui::PointerEvent& event) {
  if (!m_pressing) return;
  m_pressing = false;
  int px = 0, py = 0;
  toPageCoords(event.position, px, py);
  if (m_dragging) {
    m_dragging = false;
    if (onSelectDrag) onSelectDrag(m_pressPx, m_pressPy, px, py, true);
    return;
  }
  if (onClicked) onClicked(px, py);
}

bool PageView::scroll(const ui::ScrollEvent& event) {
  if (!onTurnRequested) return false;
  if (std::abs(event.deltaY) >= 24.0) {
    onTurnRequested(event.deltaY > 0 ? 1 : -1);
    return true;
  }
  return false;
}
