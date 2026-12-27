// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

#include "base/timer.h"
#include "engine.h"
#include "ui/image.h"
#include "ui/view.h"

struct HighlightOverlay {
  int64_t id = 0;
  int color = 0;
  std::vector<er::Rect> rects;
};

class PageView : public cutefish::ui::View {
 public:
  PageView();
  ~PageView() override;

  // Sets the current rendered page image. When animate is true and animations are enabled, transitions from the previous frame to the new one.
  void setPage(const er::PageImage& img, int direction = 0, bool animate = false);
  void clear();

  void setSpread(bool spread, int leadPages = 1);
  void setBorderless(bool borderless);
  void setBackgroundColor(uint32_t rgb);
  void setBookmarked(bool left, bool right);
  void setHighlights(std::vector<HighlightOverlay> overlays);
  void setSelectionRects(std::vector<er::Rect> rects);
  void setSearchRects(std::vector<er::Rect> rects);

  // Logical -> engine pixel coordinates.
  void toPageCoords(cutefish::ui::PointF local, int& px, int& py) const;

  // Callbacks wired by Reader.
  std::function<void(int px, int py)> onClicked;
  std::function<void(int x1, int y1, int x2, int y2, bool finished)> onSelectDrag;
  std::function<void(cutefish::ui::PointF local, int px, int py)> onContextMenu;
  std::function<void(int direction)> onTurnRequested;
  std::function<void()> onSizeSettled;

  bool acceptsPointer() const override { return true; }
  bool acceptsFocus() const override { return true; }
  cutefish::ui::CursorShape cursorShape() const override;

 protected:
  void paint(cutefish::ui::Painter& painter) override;
  void layout() override;
  void pointerPress(const cutefish::ui::PointerEvent& event) override;
  void pointerMove(const cutefish::ui::PointerEvent& event) override;
  void pointerRelease(const cutefish::ui::PointerEvent& event) override;
  bool scroll(const cutefish::ui::ScrollEvent& event) override;

 private:
  struct EdgePalette {
    uint32_t dominant = 0xFFFFFF;
    uint32_t top = 0xFFFFFF;
    uint32_t bottom = 0xFFFFFF;
    uint32_t left = 0xFFFFFF;
    uint32_t right = 0xFFFFFF;
  };
  static cutefish::ui::Image toUiImage(const er::PageImage& img);
  static EdgePalette sampleEdges(const cutefish::ui::Image& img, uint32_t engineBg, uint32_t fallback,
                                 cutefish::ui::Rect* trimOut = nullptr);
  cutefish::ui::RectF imageRect() const;
  void startAnim(int direction);
  void tickAnim();

  cutefish::ui::Image m_current;
  cutefish::ui::Image m_previous;
  int m_imgW = 0;
  int m_imgH = 0;
  bool m_spread = false;
  bool m_borderless = false;
  uint32_t m_bg = 0xFFFFFF;
  uint32_t m_adaptiveBg = 0xFFFFFF;
  EdgePalette m_edges;
  bool m_bmLeft = false;
  bool m_bmRight = false;
  std::vector<HighlightOverlay> m_highlights;
  std::vector<er::Rect> m_selection;
  std::vector<er::Rect> m_search;

  bool m_animating = false;
  int m_animDir = 1;
  double m_animT = 1.0;
  cutefish::base::Timer m_animTimer;
  cutefish::base::Timer m_resizeTimer;
  double m_lastW = 0;
  double m_lastH = 0;

  bool m_pressing = false;
  bool m_dragging = false;
  cutefish::ui::PointF m_pressPos;
  int m_pressPx = 0;
  int m_pressPy = 0;
};
