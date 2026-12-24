// SPDX-License-Identifier: GPL-3.0-or-later
// One reader window. Threading: the engine is only touched by the worker while `busy`, and only by
// the main thread otherwise. Every handler that uses the engine returns early while busy.
#include "reader.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <ctime>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <vector>

#include "annotate.h"
#include "engine.h"
#include "dict.h"
#include "export.h"
#include "library.h"
#include "pageview.h"
#include "prefs.h"
#include "store.h"

namespace {

constexpr int kFontLadder[] = {14, 16, 18, 20, 22, 24, 26, 28, 32, 36, 40, 48};  // CSS px
constexpr int kFontCount = sizeof(kFontLadder) / sizeof(kFontLadder[0]);

// Reading statistics: a gap this long between page changes is a pause and starts a new session.
constexpr double kPauseSeconds = 300;
// A book counts as finished at the library's threshold (99.5 percent read).
constexpr double kFinishedFraction = 0.995;
constexpr int kDefaultFont = 22;
constexpr guint kResizeDebounceMs = 150;  // one-shot, armed only while the window is being resized
constexpr guint kSpinnerDelayMs = 250;    // show "busy" only if layout takes longer than this
constexpr gint64 kWheelCooldownUs = 150 * 1000;
constexpr double kFlickThreshold = 40;  // accumulated touchpad scroll units that count as one flick
constexpr double kDragStart = 12;       // horizontal touchpad travel before a finger-following drag begins
constexpr double kDragFull = 0.4;       // fraction of the page width that drags a turn all the way
constexpr double kDragCommit = 0.35;    // progress at which letting go completes the turn
constexpr double kFlingSpeed = 500;     // scroll units per second at release that count as a fling
constexpr gint64 kVelocityWindowUs = 120 * 1000;  // release speed is measured over this last stretch
constexpr guint kHideSeconds = 3;       // controls hide after this long without activity
constexpr guint kSaveDebounceSeconds = 2;  // batch reading position & stats writes while flipping pages
constexpr int kColumnBase = 860;        // widest reading column (logical px) at the default text size
constexpr int kColumnMin = 700;         // ... and the narrowest cap, for small text
constexpr int kSpreadAutoWidth = 800;   // logical px: "Automatic" shows two pages at least this wide ...
constexpr int kSpreadMinWidth = 600;    // ... and "Two pages" at least this wide (each page stays readable)
constexpr double kTopZone = 56;         // pointer this close to the top edge reveals the controls

int nearestFontIndex(int px) {
  int best = 0;
  for (int i = 1; i < kFontCount; ++i)
    if (std::abs(kFontLadder[i] - px) < std::abs(kFontLadder[best] - px)) best = i;
  return best;
}

// Open reader windows by canonical book path.
std::map<std::string, GtkWidget*> g_windows;

// True while the library window is hidden because a book is open; the last reader to close brings it back.
bool g_libraryHidden = false;

struct Want {
  int w = 0, h = 0, font = 0, margin = 0;
  std::string family;
  int spacing = 100;
  bool justify = false, forceFont = false, spread = false, hyphenate = true;
  uint32_t text = 0, bg = 0xFFFFFF;
  bool operator==(const Want& o) const {
    return w == o.w && h == o.h && font == o.font && margin == o.margin && family == o.family && spacing == o.spacing &&
           justify == o.justify && forceFont == o.forceFont && spread == o.spread && hyphenate == o.hyphenate && text == o.text && bg == o.bg;
  }
  bool operator!=(const Want& o) const { return !(*this == o); }
  er::EngineSettings settings() const {
    er::EngineSettings s;
    s.fontFamily = family;
    s.fontSizePx = font;
    s.marginPx = margin;
    s.lineSpacingPct = spacing;
    s.justify = justify;
    s.forceFont = forceFont;
    s.spread = spread;
    s.hyphenate = hyphenate;
    s.textColor = text;
    s.backgroundColor = bg;
    return s;
  }
};

// crengine has 16 document slots and parsing a book borrows several, so more open books than this crash it.
constexpr int kMaxOpenBooks = 12;
// Readers alive, including a closed one still finishing its layout: each holds a document.
std::atomic<int> g_openReaders{0};

struct Reader : std::enable_shared_from_this<Reader> {
  Reader() { ++g_openReaders; }
  ~Reader() { --g_openReaders; }

  er::Engine engine;
  er::PageImage page;
  er::Store* store = nullptr;
  std::string path;       // as given
  std::string key;        // canonical path: the database key
  std::string startPos;   // saved position to restore on first open
  std::vector<er::TocEntry> toc;
  bool tocBuilt = false;

  GtkWidget *window = nullptr, *area = nullptr, *split = nullptr, *tocList = nullptr, *pageButton = nullptr;
  GtkWidget* jumpEntry = nullptr;  // the jump box, in the page button's popover
  GtkWidget* themeButton = nullptr;  // this book's theme, in its popover
  std::vector<GtkWidget*> themeChecks;  // index i is the value i - 1 (-1 is the app setting)
  GtkWidget* toolbar = nullptr;
  ErPageView* view = nullptr;
  GtkWidget *side = nullptr, *sideStack = nullptr, *bmStack = nullptr, *bmList = nullptr, *bmButton = nullptr;
  er::Dictionaries dictionaries;  // opened on the first Define
  std::vector<er::Highlight> hls;
  std::vector<int> hlFirst, hlLast;      // first and last page of each highlight in this layout (-1: not found)
  std::optional<er::TextRange> pending;  // a selection waiting for a choice in the popover
  int64_t activeHl = 0;                  // highlight the popover is for; 0: the pending selection
  bool selecting = false;
  double selX0 = 0, selY0 = 0;
  // ---- find in book (Ctrl+F) ----
  GtkWidget *findBar = nullptr, *findEntry = nullptr, *findLabel = nullptr;
  std::optional<er::TextRange> findHit;  // the current match, painted over the page
  std::string findOrigin;                // where the search began: typing searches forward from here
  // ---- editing a highlight's range ----
  int64_t editingHl = 0;                 // highlight being edited; 0: none
  std::optional<er::TextRange> editPreview;  // its range as edited so far
  GtkWidget* editBar = nullptr;
  std::string editAnchor;                // the end that stays put while one handle is dragged
  int editHandle = 0;                    // -1: dragging the start, +1: the end, 0: no drag
  GtkWidget *hlStack = nullptr, *hlList = nullptr;
  GtkWidget *exportCopy = nullptr, *exportSave = nullptr;  // under the notes list
  guint copiedTimer = 0;                                    // puts the Copy label back
  // ---- links ----
  std::vector<std::string> linkBack;  // where each followed link was taken from, newest last (Alt+Left goes back)
  GtkWidget* backButton = nullptr;
  GtkWidget* fullscreenButton = nullptr;
  std::vector<er::Bookmark> marks;
  std::vector<int> marksPage;  // page of each bookmark in the current layout (-1: not found)
  std::set<int> markPages;
  bool updatingBm = false;
  bool tocData = false;
  GtkWidget *loading = nullptr, *loadingSpinner = nullptr, *errorPage = nullptr;
  AdwWindowTitle* title = nullptr;

  // Cached clean rendered page (without overlays/ribbons) to avoid re-rasterizing on selection/overlay updates.
  GBytes* baseBytes = nullptr;
  int baseW = 0, baseH = 0, baseStride = 0;
  int basePageNum = -1;
  bool baseValid = false;
  Want baseWant;

  bool closed = false, busy = false, opened = false;
  double scale = 1;           // device pixels per logical pixel, may be fractional
  int columnW = 0, columnH = 0;  // page column, logical px, as last reported by the page widget
  int fontIdx = 4;
  int themeOverride = -1;  // this book's theme (a PrefTheme value), or -1 to follow the app setting
  int effectiveTheme() const { return themeOverride >= 0 ? themeOverride : prefs().theme; }

  // ---- reading statistics ----
  std::optional<int64_t> session;                    // the current sitting in the store
  std::chrono::steady_clock::time_point lastChange;  // when the page last changed (set on first open)
  int pendingSeconds = 0, pendingPages = 0;
  std::string pendingPos;
  double pendingProgress = 0;
  bool stateDirty = false, readingDirty = false, markedFinished = false;
  guint saveTimer = 0;

  void flushPersistence() {
    if (saveTimer) {
      g_source_remove(saveTimer);
      saveTimer = 0;
    }
    if (!store) return;
    if (readingDirty) {
      session = store->recordReading(session, key, std::time(nullptr), pendingSeconds, pendingPages);
      pendingSeconds = 0;
      pendingPages = 0;
      readingDirty = false;
    }
    if (stateDirty) {
      store->saveBookState(key, {pendingPos, pendingProgress});
      if (!markedFinished && pendingProgress >= kFinishedFraction) {
        if (store->markFinished(key, std::time(nullptr))) markedFinished = true;
      }
      stateDirty = false;
    }
  }

  static gboolean saveTimerCb(gpointer data) {
    Reader* r = static_cast<Reader*>(data);
    r->saveTimer = 0;
    if (!r->closed) r->flushPersistence();
    return G_SOURCE_REMOVE;
  }

  void scheduleFlush() {
    if (!store || closed || saveTimer) return;
    saveTimer = g_timeout_add_seconds(kSaveDebounceSeconds, saveTimerCb, this);
  }

  // Records a page change: the pages read (0 for a backward move or a jump), and the time since the last
  // change when that gap was not a pause. A pause starts a new session.
  void noteReading(int pages) {
    if (!store || !opened) return;
    auto now = std::chrono::steady_clock::now();
    double gap = std::chrono::duration<double>(now - lastChange).count();
    int seconds = 0;
    if (gap <= kPauseSeconds) {
      seconds = static_cast<int>(std::lround(gap));
    } else {
      if (readingDirty) flushPersistence();  // commit the previous sitting before starting a new one
      session.reset();
    }
    lastChange = now;
    pendingSeconds += seconds;
    pendingPages += pages;
    readingDirty = true;
    scheduleFlush();
  }
  Want want, applied;
  guint resizeTimer = 0, spinnerTimer = 0, hideTimer = 0;
  gint64 lastActivityUs = 0;
  bool overHeader = false;
  bool spreadNow = false;  // the layout we want: two facing pages
  int areaW = 0;           // page widget width, logical px
  bool dragging = false, dragBlocked = false;
  int dragDir = 0;
  double dragProgress = 0;
  std::vector<std::pair<gint64, double>> samples;  // recent (time, accumulated horizontal scroll)
  gint64 lastWheel = 0;
  double accX = 0, accY = 0;
  bool flickDone = false;

  bool ready() const { return opened && !busy && !closed; }

  // ---- state ----
  void saveState() {
    if (!store || !opened) return;
    int pages = engine.pageCount();
    pendingProgress = pages > 1 ? double(engine.currentPage()) / (pages - 1) : 0;
    pendingPos = engine.position();
    stateDirty = true;
    scheduleFlush();
  }

  // Pages in view: one, or two facing pages in a spread (the layout in effect, not the one wanted).
  int visiblePages() const { return applied.spread ? 2 : 1; }

  // A spread opens with a blank left page so the first page sits on the right, like a book. The engine
  // counts that blank page; the page numbers shown do not.
  int leadPages() const { return applied.spread ? 1 : 0; }
  int shownPage(int enginePage) const { return std::max(enginePage, leadPages()) - leadPages() + 1; }

  bool spreadMarked() {
    int cur = engine.currentPage();
    for (int i = 0; i < visiblePages(); ++i)
      if (markPages.count(cur + i)) return true;
    return false;
  }

  void updatePageLabel() {
    int cur = engine.currentPage(), total = engine.pageCount();
    std::string s = std::to_string(shownPage(cur));
    if (visiblePages() == 2 && cur >= leadPages() && cur + 2 <= total) s += "–" + std::to_string(shownPage(cur) + 1);
    s += " / " + std::to_string(std::max(1, total - leadPages()));
    gtk_menu_button_set_label(GTK_MENU_BUTTON(pageButton), s.c_str());
    if (bmButton) {
      updatingBm = true;
      gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(bmButton), spreadMarked());
      updatingBm = false;
    }
  }

  // One page or a spread, from the preference and the window width.
  bool wantSpread() const {
    switch (prefs().pageLayout) {
      case 1: return false;
      case 2: return areaW >= kSpreadMinWidth;
      default: return areaW >= kSpreadAutoWidth;
    }
  }

  // Re-decides one page or two. The column cap doubles for a spread, so a change reports a new column
  // size, which re-flows through resizeCb.
  void updateSpread() {
    spreadNow = wantSpread();
    er_page_view_set_max_column(view, columnCap());
  }

  ErTurnStyle turnStyle() const { return static_cast<ErTurnStyle>(prefs().turnStyle); }

  // The column is as wide as a comfortable line, in proportion to the text size, so a docked sidebar
  // fits beside it without changing the layout in any window wide enough for both.
  int columnCap() const {
    int one = std::max(kColumnMin, kColumnBase * kFontLadder[fontIdx] / kDefaultFont);
    return spreadNow ? 2 * one : one;
  }

  bool hasVisibleHighlights() {
    for (size_t i = 0; i < hls.size(); ++i)
      if (onVisiblePages(i)) return true;
    return false;
  }

  void invalidateBasePage() {
    baseValid = false;
    basePageNum = -1;
    g_clear_pointer(&baseBytes, g_bytes_unref);
  }

  // Renders the current page into a texture, reusing the cached clean base page when only overlays/ribbon changed.
  GdkTexture* renderTexture() {
    int cur = engine.currentPage();
    if (!baseValid || !baseBytes || basePageNum != cur || baseWant != applied) {
      engine.render(page);
      g_clear_pointer(&baseBytes, g_bytes_unref);
      auto* vec = new std::vector<uint8_t>(std::move(page.pixels));
      baseBytes = g_bytes_new_with_free_func(vec->data(), vec->size(), [](gpointer p) {
        delete static_cast<std::vector<uint8_t>*>(p);
      }, vec);
      baseW = page.width;
      baseH = page.height;
      baseStride = page.stride;
      basePageNum = cur;
      baseWant = applied;
      baseValid = true;
    }
    updatePageLabel();
    bool needRibbon = false;
    for (int i = 0; i < visiblePages(); ++i)
      if (markPages.count(cur + i)) { needRibbon = true; break; }
    bool needOverlays = hasVisibleHighlights() || pending || findHit || editingHl;
    if (!needRibbon && !needOverlays) {
      return gdk_memory_texture_new(baseW, baseH, GDK_MEMORY_B8G8R8X8, baseBytes, baseStride);
    }
    gsize size = 0;
    const void* src = g_bytes_get_data(baseBytes, &size);
    uint8_t* buf = static_cast<uint8_t*>(g_malloc(size));
    std::memcpy(buf, src, size);
    paintOverlays(buf, baseW, baseH, baseStride);
    for (int i = 0; i < visiblePages(); ++i)
      if (markPages.count(cur + i)) drawRibbon(buf, baseW, baseH, baseStride, i);
    GBytes* bytes = g_bytes_new_take(buf, size);
    GdkTexture* t = gdk_memory_texture_new(baseW, baseH, GDK_MEMORY_B8G8R8X8, bytes, baseStride);
    g_bytes_unref(bytes);
    return t;
  }

  // A bookmark ribbon in the top-right corner of a page, drawn into the page image so it turns with the page.
  void drawRibbon(uint8_t* pixels, int width, int height, int stride, int pageIndex) {
    cairo_surface_t* s = cairo_image_surface_create_for_data(pixels, CAIRO_FORMAT_RGB24, width, height, stride);
    cairo_t* cr = cairo_create(s);
    double k = scale, w = 26 * k, h = 46 * k, x = (pageIndex + 1) * (width / visiblePages()) - 44 * k;
    cairo_move_to(cr, x, 0);
    cairo_line_to(cr, x + w, 0);
    cairo_line_to(cr, x + w, h);
    cairo_line_to(cr, x + w / 2, h - 11 * k);
    cairo_line_to(cr, x, h);
    cairo_close_path(cr);
    cairo_set_source_rgb(cr, 0.82, 0.24, 0.21);
    cairo_fill(cr);
    cairo_destroy(cr);
    cairo_surface_destroy(s);
  }

  void show(int dir) {
    GdkTexture* t = renderTexture();
    if (dir != 0 && er_page_view_has_page(view) && prefs_animations_on()) {
      er_page_view_set_spread(view, visiblePages() == 2);
      er_page_view_begin(view, t, dir, turnStyle());
      er_page_view_finish(view, TRUE);
    } else {
      er_page_view_set_page(view, t);
    }
    g_object_unref(t);
  }

  void rerender() { show(0); }

  // ---- highlights and selection ----
  // Pointer position (logical px, widget coordinates) to a position in the page image.
  void toPagePx(double x, double y, int& px, int& py) const {
    px = int((x - er_page_view_column_x(view)) * scale);
    py = int(y * scale);
  }

  GdkRectangle widgetRect(const er::Rect& r) const {
    return {int(r.x / scale) + er_page_view_column_x(view), int(r.y / scale), std::max(1, int(r.w / scale)),
            std::max(1, int(r.h / scale))};
  }

  bool onVisiblePages(size_t i) {
    int cur = engine.currentPage(), last = cur + visiblePages() - 1;
    return hlFirst[i] >= 0 && hlFirst[i] <= last && hlLast[i] >= cur;
  }

  // Tints the highlights and the pending selection into the page image, under the bookmark ribbon.
  void paintOverlays(uint8_t* pixels, int width, int height, int stride) {
    if (hls.empty() && !pending && !findHit && !editingHl) return;
    cairo_surface_t* s = cairo_image_surface_create_for_data(pixels, CAIRO_FORMAT_RGB24, width, height, stride);
    cairo_t* cr = cairo_create(s);
    for (size_t i = 0; i < hls.size(); ++i) {
      if (!onVisiblePages(i) || hls[i].id == editingHl) continue;  // an edited highlight is painted as its preview
      const HighlightColor& c = highlight_color(hls[i].color);
      auto rects = engine.rangeRects(hls[i].start, hls[i].end);
      for (auto& r : rects) {
        cairo_set_source_rgba(cr, c.r, c.g, c.b, 0.42);
        cairo_rectangle(cr, r.x, r.y, r.w, r.h);
        cairo_fill(cr);
      }
      if (!hls[i].note.empty() && !rects.empty()) {  // a line under the last line marks a highlight with a note
        const er::Rect& r = rects.back();
        cairo_set_source_rgba(cr, c.r * 0.7, c.g * 0.7, c.b * 0.7, 0.95);
        cairo_rectangle(cr, r.x, r.y + r.h - 2 * scale, r.w, 2 * scale);
        cairo_fill(cr);
      }
    }
    if (pending) {
      uint32_t ac = prefs_accent_color();  // the pending selection takes the accent colour
      cairo_set_source_rgba(cr, ((ac >> 16) & 255) / 255.0, ((ac >> 8) & 255) / 255.0, (ac & 255) / 255.0, 0.32);
      for (auto& r : engine.rangeRects(pending->start, pending->end)) {
        cairo_rectangle(cr, r.x, r.y, r.w, r.h);
        cairo_fill(cr);
      }
    }
    if (findHit) {  // the current find match
      uint32_t ac = prefs_accent_color();
      cairo_set_source_rgba(cr, ((ac >> 16) & 255) / 255.0, ((ac >> 8) & 255) / 255.0, (ac & 255) / 255.0, 0.45);
      for (auto& r : engine.rangeRects(findHit->start, findHit->end)) {
        cairo_rectangle(cr, r.x, r.y, r.w, r.h);
        cairo_fill(cr);
      }
    }
    if (editingHl && editPreview) {  // the range being edited, with a handle at each end
      const er::Highlight* h = findHighlight(editingHl);
      const HighlightColor& c = highlight_color(h ? h->color : 0);
      cairo_set_source_rgba(cr, c.r, c.g, c.b, 0.55);
      for (auto& r : engine.rangeRects(editPreview->start, editPreview->end)) {
        cairo_rectangle(cr, r.x, r.y, r.w, r.h);
        cairo_fill(cr);
      }
      EditHandles eh = editHandles();
      uint32_t ac = prefs_accent_color();
      auto handle = [&](int x, int y) {
        cairo_arc(cr, x, y, 7 * scale, 0, 2 * M_PI);
        cairo_set_source_rgb(cr, ((ac >> 16) & 255) / 255.0, ((ac >> 8) & 255) / 255.0, (ac & 255) / 255.0);
        cairo_fill_preserve(cr);
        cairo_set_source_rgb(cr, 1, 1, 1);
        cairo_set_line_width(cr, 2 * scale);
        cairo_stroke(cr);
      };
      if (eh.start) handle(eh.sx, eh.sy);
      if (eh.end) handle(eh.ex, eh.ey);
    }
    cairo_destroy(cr);
    cairo_surface_destroy(s);
  }

  void clearPending() {
    if (!pending) return;
    pending.reset();
    if (ready()) rerender();
  }

  const er::Highlight* findHighlight(int64_t id) const {
    for (auto& h : hls) if (h.id == id) return &h;
    return nullptr;
  }

  // The notes list, the page and the stored state after any change to highlights.
  void refreshAnnotations() {
    if (ready()) {
      recomputeMarks();
      rerender();
    }
    rebuildNotes();
  }

  int64_t addHighlight(const er::TextRange& t, int color) {
    if (!store) return 0;
    std::string chapter = ready() ? chapterForPage(engine.pageOfRange(t.start, t.end)) : "";
    return store->addHighlight(key, t.start, t.end, t.text, chapter, color).value_or(0);
  }

  void define(const std::string& text) {
    std::string q = er::dictionaryQuery(text);
    std::vector<er::DictEntry> entries;
    if (!q.empty()) entries = dictionaries.lookup(q);
    annotate_define_dialog(window, q, entries, dictionaries.list().size(), er::Dictionaries::userDir());
  }

  void copyText(const std::string& text) {
    gdk_clipboard_set_text(gtk_widget_get_clipboard(window), text.c_str());
  }

  // The colour, note, copy and remove choices over a selection (activeHl == 0) or a highlight.
  void showPopover(const er::Rect& anchor) {
    std::shared_ptr<Reader> self = shared_from_this();
    const er::Highlight* h = activeHl ? findHighlight(activeHl) : nullptr;
    if (activeHl && !h) return;
    int64_t id = activeHl;
    AnnotateActions a;
    a.color = [self, id](int color) {
      if (self->closed) return;
      if (id) self->store->setHighlightColor(id, color);
      else if (self->pending) self->addHighlight(*self->pending, color);
      self->pending.reset();
      self->refreshAnnotations();
    };
    a.note = [self, id]() {
      if (self->closed) return;
      std::string quote, existing;
      std::optional<er::TextRange> sel;
      if (id) {
        if (const er::Highlight* h2 = self->findHighlight(id)) { quote = h2->text; existing = h2->note; }
      } else if (self->pending) {
        sel = self->pending;  // by value: the popover closing clears the pending selection
        quote = sel->text;
      }
      if (!id && !sel) return;
      annotate_note_dialog(self->window, quote, existing, [self, id, sel](const std::string& note) {
        if (self->closed || !self->store) return;
        int64_t target = id ? id : self->addHighlight(*sel, 0);
        if (target) self->store->setHighlightNote(target, note);
        self->refreshAnnotations();
      });
    };
    a.define = [self, id]() {
      if (self->closed) return;
      if (id) { if (const er::Highlight* h2 = self->findHighlight(id)) self->define(h2->text); }
      else if (self->pending) self->define(self->pending->text);
    };
    a.copy = [self, id]() {
      if (self->closed) return;
      if (id) { if (const er::Highlight* h2 = self->findHighlight(id)) self->copyText(h2->text); }
      else if (self->pending) self->copyText(self->pending->text);
    };
    if (id) a.editRange = [self, id]() {
      if (self->closed || !self->ready()) return;
      self->startEditRange(id);
    };
    if (id) a.remove = [self, id]() {
      if (self->closed) return;
      self->store->removeHighlight(id);
      self->refreshAnnotations();
    };
    a.closed = [self]() {
      if (self->closed) return;
      self->activeHl = 0;
      self->clearPending();  // a selection nobody acted on just goes away
    };
    GdkRectangle rect = widgetRect(anchor);
    annotate_popover_show(area, rect, h ? h->color : -1, h != nullptr, h && !h->note.empty(), std::move(a));
  }

  void openPending() {
    if (!pending) return;
    auto rects = engine.rangeRects(pending->start, pending->end);
    if (rects.empty()) { clearPending(); return; }
    activeHl = 0;
    showPopover(rects.back());
  }

  // A click on a highlighted word opens its popover. True if it hit one.
  bool hitHighlight(double x, double y) {
    int px, py;
    toPagePx(x, y, px, py);
    for (size_t i = 0; i < hls.size(); ++i) {
      if (!onVisiblePages(i)) continue;
      for (auto& r : engine.rangeRects(hls[i].start, hls[i].end)) {
        if (px >= r.x && px < r.x + r.w && py >= r.y && py < r.y + r.h) {
          activeHl = hls[i].id;
          showPopover(r);
          return true;
        }
      }
    }
    return false;
  }

  // ---- find in book ----
  bool findActive() const { return findBar && gtk_search_bar_get_search_mode(GTK_SEARCH_BAR(findBar)); }
  std::string findQuery() const { return gtk_editable_get_text(GTK_EDITABLE(findEntry)); }

  void openFind() {
    if (!findActive()) findOrigin = engine.position();
    gtk_search_bar_set_search_mode(GTK_SEARCH_BAR(findBar), TRUE);
    gtk_widget_grab_focus(findEntry);
    gtk_editable_select_region(GTK_EDITABLE(findEntry), 0, -1);
  }

  // Goes to the first match from the search origin as the text is typed.
  void findIncremental() {
    if (!ready()) return;
    std::string text = findQuery();
    if (text.empty()) clearFindHit();
    else findFrom(text, findOrigin, true);
  }

  // Next (Enter) or previous (Shift+Enter) match after the current one.
  void findStep(bool forward) {
    if (!ready()) return;
    std::string text = findQuery();
    if (text.empty()) return;
    std::string from = findHit ? (forward ? findHit->end : findHit->start) : findOrigin;
    findFrom(text, from, forward);
  }

  // Shows the match nearest `from` in that direction, wrapping round the book once. False if the text is not there.
  bool findFrom(const std::string& text, const std::string& from, bool forward) {
    er::TextRange hit;
    bool found = engine.findText(text, from, forward, true, hit);
    if (!found && !from.empty()) found = engine.findText(text, "", forward, true, hit);
    if (!found) {
      findHit.reset();
      gtk_label_set_text(GTK_LABEL(findLabel), "No matches");
      rerender();
      return false;
    }
    findHit = hit;
    engine.goToPosition(hit.start);
    int page = engine.pageOfRange(hit.start, hit.end);
    std::string label = page >= 0 ? "Page " + std::to_string(shownPage(page)) : "";
    gtk_label_set_text(GTK_LABEL(findLabel), label.c_str());
    afterMove();
    return true;
  }

  void clearFindHit() {
    gtk_label_set_text(GTK_LABEL(findLabel), "");
    if (!findHit) return;
    findHit.reset();
    if (ready()) rerender();
  }

  void closeFind() {
    if (closed) return;
    findOrigin.clear();
    gtk_editable_set_text(GTK_EDITABLE(findEntry), "");
    clearFindHit();
    gtk_widget_grab_focus(area);
  }

  // ---- editing a highlight's range ----
  // Handle positions in page-image pixels: the start handle sits under the first line of the range, the end
  // handle under the last. A handle whose end is on another page is not drawn.
  struct EditHandles {
    bool start = false, end = false;
    int sx = 0, sy = 0, ex = 0, ey = 0;
  };

  EditHandles editHandles() {
    EditHandles h;
    if (!editingHl || !editPreview) return h;
    auto rects = engine.rangeRects(editPreview->start, editPreview->end);
    if (rects.empty()) return h;
    int cur = engine.currentPage(), last = cur + visiblePages() - 1;
    int sp = engine.pageOfPosition(editPreview->start), ep = engine.pageOfPosition(editPreview->end);
    h.start = sp >= cur && sp <= last;
    h.end = ep >= cur && ep <= last;
    h.sx = rects.front().x;
    h.sy = rects.front().y + rects.front().h;
    h.ex = rects.back().x + rects.back().w;
    h.ey = rects.back().y + rects.back().h;
    return h;
  }

  static int distance(int a, int b) { return a > b ? a - b : b - a; }

  // -1: the start handle, +1: the end handle, 0: neither. Widget coordinates in, as from a gesture.
  int hitEditHandle(double x, double y) {
    if (!editingHl) return 0;
    EditHandles h = editHandles();
    int px, py;
    toPagePx(x, y, px, py);
    const int reach = int(18 * scale);  // a finger-sized target around each handle
    if (h.start && distance(px, h.sx) <= reach && distance(py, h.sy) <= reach) return -1;
    if (h.end && distance(px, h.ex) <= reach && distance(py, h.ey) <= reach) return 1;
    return 0;
  }

  void startEditRange(int64_t id) {
    const er::Highlight* h = findHighlight(id);
    if (!h || !ready()) return;
    if (findActive()) gtk_search_bar_set_search_mode(GTK_SEARCH_BAR(findBar), FALSE);
    editingHl = id;
    editPreview = er::TextRange{h->start, h->end, h->text};
    editHandle = 0;
    gtk_widget_set_visible(editBar, TRUE);
    rerender();
  }

  void beginEditDrag(int handle) {
    editHandle = handle;
    editAnchor = handle < 0 ? editPreview->end : editPreview->start;
  }

  // Moves the dragged end to the word under the pointer. The other end stays where it was.
  void dragEditTo(double x, double y) {
    if (!editingHl || !editHandle || !editPreview) return;
    int px, py;
    toPagePx(x, y, px, py);
    er::TextRange t;
    if (!engine.rangeToPoint(editAnchor, px, py, t)) return;
    if (editPreview->start == t.start && editPreview->end == t.end) return;
    editPreview = t;
    rerender();
  }

  void endEdit() {
    editingHl = 0;
    editPreview.reset();
    editHandle = 0;
    gtk_widget_set_visible(editBar, FALSE);
  }

  void saveEdit() {
    if (!editingHl || !editPreview) return;
    if (store && ready()) {
      std::string chapter = chapterForPage(engine.pageOfRange(editPreview->start, editPreview->end));
      store->setHighlightRange(editingHl, editPreview->start, editPreview->end, editPreview->text, chapter);
    }
    endEdit();
    refreshAnnotations();
  }

  void cancelEdit() {
    endEdit();
    if (ready()) rerender();
  }

  Want makeWant(int w, int h) const {
    ThemeColors c = prefs_theme_colors_for(effectiveTheme());
    Want n;
    n.w = w;
    n.h = h;
    n.font = int(std::lround(kFontLadder[fontIdx] * scale));
    n.margin = int(std::lround(prefs().margin * scale));
    n.family = prefs_font_family(prefs().fontChoice);
    n.spacing = prefs().lineSpacing;
    n.justify = prefs().justify;
    n.hyphenate = prefs().hyphenate;
    n.forceFont = prefs().fontChoice != 0;  // the default font leaves the book's own fonts alone
    n.spread = spreadNow;
    n.text = c.text;
    n.bg = c.background;
    return n;
  }

  // The shared preferences changed: re-flow if a text or colour setting differs from what is laid out.
  void prefsChanged() {
    if (closed || want.w <= 0 || want.h <= 0) return;
    updateSpread();  // may report a new column size (resizeCb), which rebuilds want itself
    want = makeWant(want.w, want.h);
    er_page_view_set_background(view, want.bg);
    pump();
  }

  // ---- controls (header bar) that hide while reading ----
  void armHide() {
    lastActivityUs = g_get_monotonic_time();
    if (pageButton && gtk_menu_button_get_active(GTK_MENU_BUTTON(pageButton))) return;  // the jump box is open
    if (themeButton && gtk_menu_button_get_active(GTK_MENU_BUTTON(themeButton))) return;  // the theme popover is open
    if (!hideTimer) hideTimer = g_timeout_add_seconds(kHideSeconds, hideCb, this);
  }
  static gboolean hideCb(gpointer data) {
    Reader* r = static_cast<Reader*>(data);
    r->hideTimer = 0;
    if (r->closed) return G_SOURCE_REMOVE;
    if (r->overHeader) return G_SOURCE_REMOVE;  // no timer while the pointer rests there: "leave" arms it again
    if ((r->pageButton && gtk_menu_button_get_active(GTK_MENU_BUTTON(r->pageButton))) ||
        (r->themeButton && gtk_menu_button_get_active(GTK_MENU_BUTTON(r->themeButton)))) {
      r->armHide();
      return G_SOURCE_REMOVE;
    }
    gint64 elapsedUs = g_get_monotonic_time() - r->lastActivityUs;
    gint64 limitUs = static_cast<gint64>(kHideSeconds) * G_USEC_PER_SEC;
    if (elapsedUs < limitUs) {
      guint remain = static_cast<guint>(std::max<gint64>(1, (limitUs - elapsedUs + G_USEC_PER_SEC - 1) / G_USEC_PER_SEC));
      r->hideTimer = g_timeout_add_seconds(remain, hideCb, r);
    } else {
      adw_toolbar_view_set_reveal_top_bars(ADW_TOOLBAR_VIEW(r->toolbar), FALSE);
    }
    return G_SOURCE_REMOVE;
  }
  bool controlsShown() const { return adw_toolbar_view_get_reveal_top_bars(ADW_TOOLBAR_VIEW(toolbar)); }
  void showControls() {
    adw_toolbar_view_set_reveal_top_bars(ADW_TOOLBAR_VIEW(toolbar), TRUE);
    armHide();
  }
  void toggleControls() {
    if (controlsShown()) {
      if (hideTimer) { g_source_remove(hideTimer); hideTimer = 0; }
      adw_toolbar_view_set_reveal_top_bars(ADW_TOOLBAR_VIEW(toolbar), FALSE);
    } else {
      showControls();
    }
  }

  void afterMove() {
    rerender();
    noteReading(0);
    saveState();
  }

  void turn(int dir) {
    if (!ready() || dragging) return;
    er_page_view_complete(view, TRUE);  // a turn still animating snaps to its end first
    if (!(dir > 0 ? engine.nextPage() : engine.prevPage())) return;
    show(dir);
    noteReading(dir > 0 ? visiblePages() : 0);
    saveState();
  }

  // ---- finger-following touchpad swipe ----
  void beginDrag(int dir) {
    er_page_view_complete(view, TRUE);
    if (!prefs_animations_on() || !(dir > 0 ? engine.nextPage() : engine.prevPage())) {
      dragBlocked = true;
      return;
    }
    GdkTexture* t = renderTexture();
    er_page_view_set_spread(view, visiblePages() == 2);
    er_page_view_begin(view, t, dir, turnStyle());
    g_object_unref(t);
    dragging = true;
    dragDir = dir;
    dragProgress = 0;
  }

  void endDrag() {
    if (!dragging) return;
    dragging = false;
    // Release speed along the drag direction (positive: still moving forward), over the last 120 ms.
    // A pause before lifting gives zero, so only a real fling counts.
    gint64 now = g_get_monotonic_time();
    double speed = 0;
    if (!samples.empty() && now - samples.back().first < 2 * kVelocityWindowUs) {
      for (auto& s : samples) {
        if (samples.back().first - s.first > kVelocityWindowUs) continue;
        double dt = (samples.back().first - s.first) / 1e6;
        if (dt > 0.005) speed = dragDir * (samples.back().second - s.second) / dt;
        break;
      }
    }
    samples.clear();
    bool commit = speed < -kFlingSpeed ? false : (dragProgress >= kDragCommit || speed > kFlingSpeed);
    if (!commit) {
      if (dragDir > 0) engine.prevPage(); else engine.nextPage();  // back to where we were
      updatePageLabel();
    }
    er_page_view_finish(view, commit);
    if (commit) {
      noteReading(dragDir > 0 ? visiblePages() : 0);
      saveState();
    }
  }

  void jumpToPage(int p) {
    if (!ready()) return;
    engine.goToPage(p);
    afterMove();
  }

  // Goes to what the jump box holds: a page number as the header shows it ("42"), or a percentage of the
  // book ("50%"), on the same scale as the library's "N% read". Out-of-range numbers go to the nearest
  // end. Returns false for text it cannot read.
  bool jumpTo(const std::string& text) {
    if (!ready()) return false;
    std::string s = text;
    s.erase(0, s.find_first_not_of(" \t"));
    s.erase(s.find_last_not_of(" \t") + 1);
    if (s.empty()) return false;
    int total = engine.pageCount();
    int target = 0;
    if (s.back() == '%') {
      std::string num = s.substr(0, s.size() - 1);
      char* end = nullptr;
      double pct = g_ascii_strtod(num.c_str(), &end);
      if (num.empty() || end == num.c_str() || *end != '\0' || !(pct >= 0 && pct <= 100)) return false;
      target = static_cast<int>(std::lround(pct / 100 * (total - 1)));  // the scale of saveState's progress
    } else {
      if (s.size() > 9 || !std::all_of(s.begin(), s.end(), [](unsigned char c) { return std::isdigit(c) != 0; })) return false;
      long n = std::strtol(s.c_str(), nullptr, 10);
      if (n < 1) return false;
      target = static_cast<int>(n) - 1 + leadPages();  // shownPage() counts from the first visible page
    }
    engine.goToPage(target);  // clamped to the book
    afterMove();
    return true;
  }

  void jumpFromEntry() {
    if (jumpTo(gtk_editable_get_text(GTK_EDITABLE(jumpEntry)))) {
      gtk_menu_button_popdown(GTK_MENU_BUTTON(pageButton));
    } else {
      gtk_widget_add_css_class(jumpEntry, "error");
    }
  }

  void toggleFullscreen() {
    if (gtk_window_is_fullscreen(GTK_WINDOW(window))) gtk_window_unfullscreen(GTK_WINDOW(window));
    else gtk_window_fullscreen(GTK_WINDOW(window));
  }

  // Ctrl+J: shows the controls (the box hangs from the header) and opens the jump box.
  void openJump() {
    showControls();
    gtk_menu_button_popup(GTK_MENU_BUTTON(pageButton));
  }

  // ---- links and footnotes ----
  void updateBackButton() { if (backButton) gtk_widget_set_visible(backButton, !linkBack.empty()); }

  // Goes to an internal link's destination and remembers where it was taken from.
  void gotoLink(const std::string& position) {
    if (!ready()) return;
    std::string here = engine.position();
    if (!engine.goToPosition(position)) return;
    if (!here.empty() && (linkBack.empty() || linkBack.back() != here)) linkBack.push_back(here);
    if (linkBack.size() > 50) linkBack.erase(linkBack.begin());
    updateBackButton();
    afterMove();
    showControls();  // so the Back button is in view
  }

  void linkGoBack() {
    if (!ready() || linkBack.empty()) return;
    std::string target = linkBack.back();
    linkBack.pop_back();
    updateBackButton();
    if (engine.goToPosition(target)) afterMove();
  }

  // Only web and mail links leave the book, and only after the reader has seen the address.
  void openExternal(const std::string& url);

  // A click on a link. A footnote reference shows its note over the page; any other internal link jumps; an external
  // link asks first. True if the point was on a link.
  bool followLink(double x, double y) {
    int px, py;
    toPagePx(x, y, px, py);
    er::LinkTarget t;
    if (!engine.linkAt(px, py, t)) return false;
    if (t.external) {
      openExternal(t.url);
    } else if (!t.note.empty()) {
      std::shared_ptr<Reader> self = shared_from_this();
      std::string position = t.position;
      annotate_note_popover_show(area, widgetRect(t.rect), t.note, [self, position]() {
        if (!self->closed) self->gotoLink(position);
      });
    } else {
      gotoLink(t.position);
    }
    return true;
  }

  // ---- export of highlights and notes ----
  std::string bookTitle() {
    std::string t = engine.title();
    return t.empty() ? std::filesystem::path(path).stem().string() : t;
  }

  // Markdown for every highlight, in book order.
  std::string notesMarkdown() {
    std::vector<size_t> order(hls.size());
    for (size_t i = 0; i < order.size(); ++i) order[i] = i;
    std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) { return hlFirst[a] < hlFirst[b]; });
    std::vector<er::ExportItem> items;
    for (size_t i : order) items.push_back({hls[i].chapter, hls[i].text, hls[i].note});
    return er::highlightsMarkdown(bookTitle(), engine.author(), items);
  }

  void exportToClipboard() {
    if (!ready() || hls.empty()) return;
    copyText(notesMarkdown());
    gtk_button_set_label(GTK_BUTTON(exportCopy), "Copied");
    if (copiedTimer) g_source_remove(copiedTimer);
    copiedTimer = g_timeout_add_seconds(2, copiedCb, this);
  }
  static gboolean copiedCb(gpointer data) {
    Reader* r = static_cast<Reader*>(data);
    r->copiedTimer = 0;
    if (!r->closed) gtk_button_set_label(GTK_BUTTON(r->exportCopy), "Copy all");
    return G_SOURCE_REMOVE;
  }

  void exportToFile();

  // ---- layout on a worker thread ----
  void setBusyUi(bool on, const char* text) {
    if (on) {
      adw_status_page_set_title(ADW_STATUS_PAGE(loading), text);
      if (loadingSpinner) gtk_spinner_set_spinning(GTK_SPINNER(loadingSpinner), TRUE);
      gtk_widget_set_visible(loading, TRUE);
    } else {
      if (loadingSpinner) gtk_spinner_set_spinning(GTK_SPINNER(loadingSpinner), FALSE);
      gtk_widget_set_visible(loading, FALSE);
    }
  }

  void changeFont(int idx) {
    idx = std::max(0, std::min(idx, kFontCount - 1));
    if (idx == fontIdx) return;
    fontIdx = idx;
    if (store) {
      store->setBookIntSetting(key, "font_px", kFontLadder[fontIdx]);
      store->setIntSetting("font_px", kFontLadder[fontIdx]);  // the default for books without their own size
    }
    er_page_view_set_max_column(view, columnCap());  // may report a new column size, which re-flows
    want = makeWant(want.w, want.h);
    pump();
  }

  // This book's theme: a PrefTheme value, or -1 to follow the app setting. Page colours only: the
  // window keeps the app's colour scheme, which libadwaita sets for the whole app.
  void setThemeOverride(int t) {
    themeOverride = t;
    if (store) {
      if (t >= 0) store->setBookIntSetting(key, "theme", t);
      else store->removeBookIntSetting(key, "theme");
    }
    prefsChanged();
  }
  void syncThemeChecks() {
    if (themeChecks.size() == 5) gtk_check_button_set_active(GTK_CHECK_BUTTON(themeChecks[themeOverride + 1]), TRUE);
  }

  void pump();  // defined below: needs the task callbacks

  // ---- table of contents and bookmarks ----
  void loadToc();
  void buildToc();
  void selectCurrentChapter();
  void recomputeMarks();
  void toggleBookmark();
  void rebuildBookmarks();
  void rebuildNotes();
  std::string chapterForPage(int page);
};

struct Job {
  std::shared_ptr<Reader> r;
  Want want;
  bool first = false;
  std::string startPos;
  bool ok = true;
};

void jobWorker(GTask* task, gpointer, gpointer data, GCancellable*) {
  Job* j = static_cast<Job*>(data);
  Reader& r = *j->r;
  if (j->first) {
    j->ok = r.engine.open(r.path, j->want.w, j->want.h, j->want.settings());
    if (j->ok) {
      r.engine.pageCount();  // forces whole-book layout here, not on the UI thread
      if (!j->startPos.empty()) r.engine.goToPosition(j->startPos);
    }
  } else {
    r.engine.apply(j->want.w, j->want.h, j->want.settings());
    r.engine.pageCount();
  }
  g_task_return_boolean(task, TRUE);
}

void jobDone(GObject*, GAsyncResult*, gpointer data) {
  Job* j = static_cast<Job*>(data);
  std::shared_ptr<Reader> r = j->r;
  r->busy = false;
  if (r->spinnerTimer) { g_source_remove(r->spinnerTimer); r->spinnerTimer = 0; }
  if (r->closed) return;
  r->setBusyUi(false, "");
  if (j->first) {
    if (!j->ok) {
      gtk_widget_set_visible(r->errorPage, TRUE);
      return;
    }
    r->opened = true;
    r->lastChange = std::chrono::steady_clock::now();
    // A library book imported before series were read gets its series from the book the first time it is opened.
    if (r->store) r->store->fillLibrarySeries(r->key, r->engine.series(), r->engine.seriesIndex());
    std::string t = r->engine.title();
    if (t.empty()) t = std::filesystem::path(r->path).stem().string();
    adw_window_title_set_title(r->title, t.c_str());
    adw_window_title_set_subtitle(r->title, r->engine.author().c_str());
    gtk_window_set_title(GTK_WINDOW(r->window), t.c_str());
  }
  r->applied = j->want;
  r->invalidateBasePage();
  r->tocBuilt = false;  // page numbers in the TOC belong to the old layout
  r->tocData = false;
  if (r->want != r->applied) { r->pump(); return; }
  r->recomputeMarks();
  r->rerender();
  r->saveState();
  if (adw_overlay_split_view_get_show_sidebar(ADW_OVERLAY_SPLIT_VIEW(r->split))) {
    r->buildToc();
    r->rebuildBookmarks();
    r->rebuildNotes();
  }
}

gboolean spinnerCb(gpointer data) {
  Reader* r = static_cast<Reader*>(data);
  r->spinnerTimer = 0;
  if (r->busy && !r->closed) r->setBusyUi(true, r->opened ? "Reflowing…" : "Opening…");
  return G_SOURCE_REMOVE;
}

void Reader::pump() {
  if (busy || closed || want.w <= 0 || want.h <= 0) return;
  if (opened && want == applied) return;
  busy = true;
  if (!spinnerTimer) spinnerTimer = g_timeout_add(kSpinnerDelayMs, spinnerCb, this);
  Job* j = new Job{shared_from_this(), want, !opened, startPos, true};
  GTask* t = g_task_new(nullptr, nullptr, jobDone, j);
  g_task_set_task_data(t, j, [](gpointer p) { delete static_cast<Job*>(p); });
  g_task_run_in_thread(t, jobWorker);
  g_object_unref(t);
}

// ---- TOC sidebar ----
void tocRowActivated(GtkListBox*, GtkListBoxRow* row, gpointer data) {
  Reader* r = static_cast<Reader*>(data);
  if (!r->ready()) return;
  size_t i = static_cast<size_t>(GPOINTER_TO_INT(g_object_get_data(G_OBJECT(row), "toc-index")));
  if (i >= r->toc.size()) return;
  if (r->engine.goToPosition(r->toc[i].position)) r->afterMove();  // the sidebar stays docked
  gtk_widget_grab_focus(r->area);
}

void Reader::loadToc() {
  if (!tocData) {
    toc = engine.toc();
    tocData = true;
  }
}

std::string Reader::chapterForPage(int page) {
  loadToc();
  int idx = -1;
  for (size_t i = 0; i < toc.size(); ++i)
    if (toc[i].page <= page) idx = static_cast<int>(i);
  return idx < 0 ? "" : toc[idx].title;
}

void Reader::buildToc() {
  if (!ready()) return;
  if (!tocBuilt) {
    loadToc();
    gtk_list_box_remove_all(GTK_LIST_BOX(tocList));
    for (size_t i = 0; i < toc.size(); ++i) {
      GtkWidget* label = gtk_label_new(toc[i].title.c_str());
      gtk_label_set_xalign(GTK_LABEL(label), 0);
      gtk_label_set_ellipsize(GTK_LABEL(label), PANGO_ELLIPSIZE_END);
      gtk_widget_set_margin_start(label, 12 + 16 * toc[i].level);
      gtk_widget_set_margin_end(label, 12);
      gtk_widget_set_margin_top(label, 8);
      gtk_widget_set_margin_bottom(label, 8);
      gtk_widget_set_tooltip_text(label, toc[i].title.c_str());
      GtkWidget* row = gtk_list_box_row_new();
      gtk_list_box_row_set_child(GTK_LIST_BOX_ROW(row), label);
      g_object_set_data(G_OBJECT(row), "toc-index", GINT_TO_POINTER(static_cast<int>(i)));
      gtk_list_box_append(GTK_LIST_BOX(tocList), row);
    }
    tocBuilt = true;
  }
  selectCurrentChapter();
}

void Reader::selectCurrentChapter() {
  int cur = engine.currentPage(), idx = -1;
  for (size_t i = 0; i < toc.size(); ++i)
    if (toc[i].page <= cur) idx = static_cast<int>(i);
  if (idx < 0) return;
  GtkListBoxRow* row = gtk_list_box_get_row_at_index(GTK_LIST_BOX(tocList), idx);
  if (!row) return;
  gtk_list_box_select_row(GTK_LIST_BOX(tocList), row);
  GtkWidget* focus = gtk_window_get_focus(GTK_WINDOW(window));
  if (focus && gtk_widget_is_ancestor(focus, side)) gtk_widget_grab_focus(GTK_WIDGET(row));
}

// ---- bookmarks ----
void Reader::recomputeMarks() {
  marks.clear();
  marksPage.clear();
  markPages.clear();
  hls.clear();
  hlFirst.clear();
  hlLast.clear();
  if (!store || !opened) return;
  hls = store->highlights(key);
  for (auto& h : hls) {
    int first = engine.pageOfPosition(h.start), last = engine.pageOfPosition(h.end);
    hlFirst.push_back(first);
    hlLast.push_back(last < first ? first : last);  // an end the engine cannot place still has its start page
  }
  marks = store->bookmarks(key);
  for (auto& m : marks) {
    int p = engine.pageOfPosition(m.position);
    marksPage.push_back(p);
    if (p >= 0) markPages.insert(p);
  }
}

void Reader::toggleBookmark() {
  if (!ready() || !store) return;
  int cur = engine.currentPage();
  if (spreadMarked()) {
    for (size_t i = 0; i < marks.size(); ++i)
      if (marksPage[i] >= cur && marksPage[i] < cur + visiblePages()) store->removeBookmark(marks[i].id);
  } else {
    std::string snippet = engine.pageSnippet(90);
    if (snippet.empty()) snippet = "Page " + std::to_string(shownPage(cur));  // an image-only page has no text
    store->addBookmark(key, engine.position(), chapterForPage(cur), snippet);
  }
  recomputeMarks();
  rerender();  // redraws the page with or without its ribbon
  if (adw_overlay_split_view_get_show_sidebar(ADW_OVERLAY_SPLIT_VIEW(split))) rebuildBookmarks();
}

void bookmarkDelete(GtkButton* b, gpointer data) {
  Reader* r = static_cast<Reader*>(data);
  int64_t id = static_cast<int64_t>(reinterpret_cast<intptr_t>(g_object_get_data(G_OBJECT(b), "bm-id")));
  if (!r->ready() || !r->store) return;
  r->store->removeBookmark(id);
  r->recomputeMarks();
  r->rerender();
  r->rebuildBookmarks();
}

void bookmarkActivated(GtkListBox*, GtkListBoxRow* row, gpointer data) {
  Reader* r = static_cast<Reader*>(data);
  if (!r->ready()) return;
  int64_t id = static_cast<int64_t>(reinterpret_cast<intptr_t>(g_object_get_data(G_OBJECT(row), "bm-id")));
  for (auto& m : r->marks) {
    if (m.id != id) continue;
    if (r->engine.goToPosition(m.position)) r->afterMove();
    break;
  }
  gtk_widget_grab_focus(r->area);
}

void Reader::rebuildBookmarks() {
  if (!bmList) return;
  gtk_list_box_remove_all(GTK_LIST_BOX(bmList));
  std::vector<size_t> order(marks.size());
  for (size_t i = 0; i < order.size(); ++i) order[i] = i;
  std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) { return marksPage[a] < marksPage[b]; });
  for (size_t i : order) {
    const er::Bookmark& m = marks[i];
    GtkWidget* row = adw_action_row_new();
    adw_preferences_row_set_use_markup(ADW_PREFERENCES_ROW(row), FALSE);  // book text may contain & or <
    adw_preferences_row_set_title(ADW_PREFERENCES_ROW(row), (m.chapter.empty() ? m.snippet : m.chapter).c_str());
    if (!m.chapter.empty()) adw_action_row_set_subtitle(ADW_ACTION_ROW(row), m.snippet.c_str());
    adw_action_row_set_subtitle_lines(ADW_ACTION_ROW(row), 2);
    adw_action_row_set_title_lines(ADW_ACTION_ROW(row), 1);
    gtk_list_box_row_set_activatable(GTK_LIST_BOX_ROW(row), TRUE);
    GtkWidget* page = gtk_label_new(marksPage[i] >= 0 ? std::to_string(shownPage(marksPage[i])).c_str() : "");
    gtk_widget_add_css_class(page, "dim-label");
    gtk_widget_add_css_class(page, "numeric");
    adw_action_row_add_suffix(ADW_ACTION_ROW(row), page);
    GtkWidget* del = gtk_button_new_from_icon_name("user-trash-symbolic");
    gtk_widget_add_css_class(del, "flat");
    gtk_widget_set_valign(del, GTK_ALIGN_CENTER);
    gtk_widget_set_tooltip_text(del, "Remove bookmark");
    g_object_set_data(G_OBJECT(del), "bm-id", reinterpret_cast<gpointer>(static_cast<intptr_t>(m.id)));
    g_signal_connect(del, "clicked", G_CALLBACK(bookmarkDelete), this);
    adw_action_row_add_suffix(ADW_ACTION_ROW(row), del);
    g_object_set_data(G_OBJECT(row), "bm-id", reinterpret_cast<gpointer>(static_cast<intptr_t>(m.id)));
    gtk_list_box_append(GTK_LIST_BOX(bmList), row);
  }
  gtk_stack_set_visible_child_name(GTK_STACK(bmStack), marks.empty() ? "empty" : "list");
}

void noteDelete(GtkButton* b, gpointer data) {
  Reader* r = static_cast<Reader*>(data);
  int64_t id = static_cast<int64_t>(reinterpret_cast<intptr_t>(g_object_get_data(G_OBJECT(b), "hl-id")));
  if (!r->ready() || !r->store) return;
  r->store->removeHighlight(id);
  r->refreshAnnotations();
}

void noteActivated(GtkListBox*, GtkListBoxRow* row, gpointer data) {
  Reader* r = static_cast<Reader*>(data);
  if (!r->ready()) return;
  int64_t id = static_cast<int64_t>(reinterpret_cast<intptr_t>(g_object_get_data(G_OBJECT(row), "hl-id")));
  if (const er::Highlight* h = r->findHighlight(id)) {
    if (r->engine.goToPosition(h->start)) r->afterMove();
  }
  gtk_widget_grab_focus(r->area);
}

void Reader::rebuildNotes() {
  if (!hlList) return;
  gtk_list_box_remove_all(GTK_LIST_BOX(hlList));
  std::vector<size_t> order(hls.size());
  for (size_t i = 0; i < order.size(); ++i) order[i] = i;
  std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) { return hlFirst[a] < hlFirst[b]; });
  for (size_t i : order) {
    const er::Highlight& h = hls[i];
    GtkWidget* row = adw_action_row_new();
    adw_preferences_row_set_use_markup(ADW_PREFERENCES_ROW(row), FALSE);  // book text may contain & or <
    adw_preferences_row_set_title(ADW_PREFERENCES_ROW(row), h.text.c_str());
    adw_action_row_set_title_lines(ADW_ACTION_ROW(row), 2);
    std::string sub = h.note.empty() ? h.chapter : h.note;
    if (!sub.empty()) adw_action_row_set_subtitle(ADW_ACTION_ROW(row), sub.c_str());
    adw_action_row_set_subtitle_lines(ADW_ACTION_ROW(row), 3);
    gtk_list_box_row_set_activatable(GTK_LIST_BOX_ROW(row), TRUE);
    const HighlightColor& c = highlight_color(h.color);
    GtkWidget* swatch = gtk_label_new(nullptr);
    char mark[96];
    std::snprintf(mark, sizeof mark, "<span foreground=\"#%02x%02x%02x\" size=\"x-large\">▌</span>", int(c.r * 255),
                  int(c.g * 255), int(c.b * 255));
    gtk_label_set_markup(GTK_LABEL(swatch), mark);
    adw_action_row_add_prefix(ADW_ACTION_ROW(row), swatch);
    GtkWidget* pg = gtk_label_new(hlFirst[i] >= 0 ? std::to_string(shownPage(hlFirst[i])).c_str() : "");
    gtk_widget_add_css_class(pg, "dim-label");
    gtk_widget_add_css_class(pg, "numeric");
    adw_action_row_add_suffix(ADW_ACTION_ROW(row), pg);
    GtkWidget* del = gtk_button_new_from_icon_name("user-trash-symbolic");
    gtk_widget_add_css_class(del, "flat");
    gtk_widget_set_valign(del, GTK_ALIGN_CENTER);
    gtk_widget_set_tooltip_text(del, "Remove highlight");
    g_object_set_data(G_OBJECT(del), "hl-id", reinterpret_cast<gpointer>(static_cast<intptr_t>(h.id)));
    g_signal_connect(del, "clicked", G_CALLBACK(noteDelete), this);
    adw_action_row_add_suffix(ADW_ACTION_ROW(row), del);
    g_object_set_data(G_OBJECT(row), "hl-id", reinterpret_cast<gpointer>(static_cast<intptr_t>(h.id)));
    gtk_list_box_append(GTK_LIST_BOX(hlList), row);
  }
  gtk_stack_set_visible_child_name(GTK_STACK(hlStack), hls.empty() ? "empty" : "list");
  if (exportCopy) gtk_widget_set_sensitive(exportCopy, !hls.empty());
  if (exportSave) gtk_widget_set_sensitive(exportSave, !hls.empty());
}

struct ExternalData {
  std::shared_ptr<Reader> r;
  std::string url;
};

void Reader::openExternal(const std::string& url) {
  // Anything but web and mail links (file:, javascript:, a custom scheme) is ignored.
  auto starts = [&](const char* p) { return g_ascii_strncasecmp(url.c_str(), p, std::strlen(p)) == 0; };
  if (!starts("http://") && !starts("https://") && !starts("mailto:")) return;
  AdwDialog* d = adw_alert_dialog_new("Open this link?", url.c_str());
  adw_alert_dialog_add_responses(ADW_ALERT_DIALOG(d), "cancel", "Cancel", "open", "Open", nullptr);
  adw_alert_dialog_set_default_response(ADW_ALERT_DIALOG(d), "cancel");
  adw_alert_dialog_set_close_response(ADW_ALERT_DIALOG(d), "cancel");
  auto* data = new ExternalData{shared_from_this(), url};
  g_signal_connect_data(d, "response", G_CALLBACK(+[](AdwAlertDialog*, const char* response, gpointer p) {
    auto* e = static_cast<ExternalData*>(p);
    if (e->r->closed || std::string(response) != "open") return;
    GtkUriLauncher* l = gtk_uri_launcher_new(e->url.c_str());
    gtk_uri_launcher_launch(l, GTK_WINDOW(e->r->window), nullptr, +[](GObject* src, GAsyncResult* res, gpointer) {
      gtk_uri_launcher_launch_finish(GTK_URI_LAUNCHER(src), res, nullptr);  // nothing to report: the browser opens or not
      g_object_unref(src);
    }, nullptr);
  }), data, [](gpointer p, GClosure*) { delete static_cast<ExternalData*>(p); }, G_CONNECT_DEFAULT);
  adw_dialog_present(d, window);
}

struct SaveData {
  std::shared_ptr<Reader> r;
  std::string text;
};

void Reader::exportToFile() {
  if (!ready() || hls.empty()) return;
  GtkFileDialog* dlg = gtk_file_dialog_new();
  gtk_file_dialog_set_title(dlg, "Save Highlights");
  gtk_file_dialog_set_initial_name(dlg, er::highlightsFileName(bookTitle()).c_str());
  GtkFileFilter* filter = gtk_file_filter_new();
  gtk_file_filter_set_name(filter, "Markdown (*.md)");
  gtk_file_filter_add_pattern(filter, "*.md");
  GListStore* filters = g_list_store_new(GTK_TYPE_FILE_FILTER);
  g_list_store_append(filters, filter);
  gtk_file_dialog_set_filters(dlg, G_LIST_MODEL(filters));
  g_object_unref(filter);
  g_object_unref(filters);
  gtk_file_dialog_save(dlg, GTK_WINDOW(window), nullptr, +[](GObject* src, GAsyncResult* res, gpointer p) {
    auto* s = static_cast<SaveData*>(p);
    GFile* f = gtk_file_dialog_save_finish(GTK_FILE_DIALOG(src), res, nullptr);  // null: cancelled
    if (f && !s->r->closed) {
      GError* err = nullptr;
      if (!g_file_replace_contents(f, s->text.data(), s->text.size(), nullptr, FALSE, G_FILE_CREATE_NONE, nullptr, nullptr, &err)) {
        AdwDialog* d = adw_alert_dialog_new("Could not save the file", err ? err->message : "");
        adw_alert_dialog_add_responses(ADW_ALERT_DIALOG(d), "ok", "OK", nullptr);
        adw_dialog_present(d, s->r->window);
        g_clear_error(&err);
      }
    }
    if (f) g_object_unref(f);
    delete s;
  }, new SaveData{shared_from_this(), notesMarkdown()});
  g_object_unref(dlg);
}

void sidebarToggled(GObject*, GParamSpec*, gpointer data) {
  Reader* r = static_cast<Reader*>(data);
  bool shown = adw_overlay_split_view_get_show_sidebar(ADW_OVERLAY_SPLIT_VIEW(r->split));
  if (shown) {
    r->buildToc();
    r->rebuildBookmarks();
    r->rebuildNotes();
  } else {
    gtk_widget_grab_focus(r->area);
  }
}

// ---- drawing and sizing ----
gboolean resizeTimerCb(gpointer data) {
  Reader* r = static_cast<Reader*>(data);
  r->resizeTimer = 0;
  r->pump();
  return G_SOURCE_REMOVE;
}

void widthCb(int width, gpointer data) {
  Reader* r = static_cast<Reader*>(data);
  r->areaW = width;
  bool was = r->spreadNow;
  if (r->wantSpread() != was) r->updateSpread();
}

void resizeCb(int w, int h, gpointer data) {
  Reader* r = static_cast<Reader*>(data);
  r->columnW = w;
  r->columnH = h;
  r->scale = er_page_view_scale(r->view);
  r->want = r->makeWant(int(std::lround(w * r->scale)), int(std::lround(h * r->scale)));
  if (!r->opened && !r->busy) {
    r->pump();  // first open: no reason to wait
    return;
  }
  // Re-layout is whole-book work: wait until the user stops dragging the window edge.
  if (r->resizeTimer) g_source_remove(r->resizeTimer);
  r->resizeTimer = g_timeout_add(kResizeDebounceMs, resizeTimerCb, r);
}

// The window moved to a screen with another scale, or the compositor has just told us the real one. The
// logical size may be the same, so no resize is reported.
void scaleChanged(GdkSurface*, GParamSpec*, gpointer data) {
  Reader* r = static_cast<Reader*>(data);
  if (r->closed || r->columnW <= 0 || er_page_view_scale(r->view) == r->scale) return;
  resizeCb(r->columnW, r->columnH, r);
}

void windowRealized(GtkWidget* w, gpointer) {
  GdkSurface* s = gtk_native_get_surface(GTK_NATIVE(w));
#if GTK_CHECK_VERSION(4, 12, 0)
  const char* signal = "notify::scale";
#else
  const char* signal = "notify::scale-factor";
#endif
  g_signal_connect_object(s, signal, G_CALLBACK(+[](GdkSurface* surface, GParamSpec* p, gpointer win) {
    auto* sp = static_cast<std::shared_ptr<Reader>*>(g_object_get_data(G_OBJECT(win), "reader"));
    if (sp) scaleChanged(surface, p, sp->get());
  }), w, G_CONNECT_DEFAULT);
}

// ---- input ----
gboolean keyCb(GtkEventControllerKey*, guint key, guint, GdkModifierType mods, gpointer data) {
  Reader* r = static_cast<Reader*>(data);
  if (r->pageButton && gtk_menu_button_get_active(GTK_MENU_BUTTON(r->pageButton))) return FALSE;  // the jump box has the keys
  if (r->themeButton && gtk_menu_button_get_active(GTK_MENU_BUTTON(r->themeButton))) return FALSE;  // the theme popover has the keys
  AdwOverlaySplitView* split = ADW_OVERLAY_SPLIT_VIEW(r->split);
  bool ctrl = mods & GDK_CONTROL_MASK;
  if (ctrl && key == GDK_KEY_comma) {
    preferences_show(r->window, r->store);
    return TRUE;
  }
  if (key == GDK_KEY_F11) {
    r->toggleFullscreen();
    return TRUE;
  }
  if (ctrl && (key == GDK_KEY_t || key == GDK_KEY_T)) {
    r->showControls();
    adw_overlay_split_view_set_show_sidebar(split, !adw_overlay_split_view_get_show_sidebar(split));
    return TRUE;
  }
  if (ctrl && (key == GDK_KEY_f || key == GDK_KEY_F)) {
    if (r->ready()) r->openFind();
    return TRUE;
  }
  if (ctrl && (key == GDK_KEY_b || key == GDK_KEY_B)) {
    if (r->ready()) r->toggleBookmark();
    return TRUE;
  }
  // The sidebar stays docked while reading. While focus is inside it, the lists get the keys
  // (arrows, Enter); Escape hands focus back to the page.
  GtkWidget* focus = gtk_window_get_focus(GTK_WINDOW(r->window));
  if (adw_overlay_split_view_get_show_sidebar(split) && focus && gtk_widget_is_ancestor(focus, r->side)) {
    if (key == GDK_KEY_Escape) {
      gtk_widget_grab_focus(r->area);
      return TRUE;
    }
    return FALSE;
  }
  // The find entry takes its own keys (typing, Space, arrows). Escape closes the find bar, or cancels an edit.
  if (focus && gtk_widget_is_ancestor(focus, r->findBar)) return FALSE;
  if (r->findActive() && key == GDK_KEY_Escape) {
    gtk_search_bar_set_search_mode(GTK_SEARCH_BAR(r->findBar), FALSE);
    return TRUE;
  }
  if (r->editingHl && key == GDK_KEY_Escape) {
    r->cancelEdit();
    return TRUE;
  }
  if (r->editingHl && (key == GDK_KEY_Return || key == GDK_KEY_KP_Enter)) {
    r->saveEdit();
    return TRUE;
  }
  if (r->pending && key == GDK_KEY_Escape) {
    r->clearPending();
    return TRUE;
  }
  if (r->pending && ctrl && (key == GDK_KEY_c || key == GDK_KEY_C)) {
    r->copyText(r->pending->text);
    return TRUE;
  }
  if (r->pending && ctrl && (key == GDK_KEY_d || key == GDK_KEY_D)) {
    std::string text = r->pending->text;
    r->clearPending();
    r->define(text);
    return TRUE;
  }
  if (key == GDK_KEY_Escape) {
    if (gtk_window_is_fullscreen(GTK_WINDOW(r->window))) {
      gtk_window_unfullscreen(GTK_WINDOW(r->window));
    } else {
      r->toggleControls();
    }
    return TRUE;
  }
  if ((mods & GDK_ALT_MASK) && key == GDK_KEY_Left) {  // back from a followed link
    r->linkGoBack();
    return TRUE;
  }
  if (!r->ready()) return FALSE;
  if (ctrl) {
    switch (key) {
      case GDK_KEY_plus: case GDK_KEY_equal: case GDK_KEY_KP_Add: r->changeFont(r->fontIdx + 1); return TRUE;
      case GDK_KEY_minus: case GDK_KEY_KP_Subtract: r->changeFont(r->fontIdx - 1); return TRUE;
      case GDK_KEY_0: case GDK_KEY_KP_0: r->changeFont(nearestFontIndex(kDefaultFont)); return TRUE;
      case GDK_KEY_j: case GDK_KEY_J: r->openJump(); return TRUE;
      default: return FALSE;
    }
  }
  switch (key) {
    case GDK_KEY_Right: case GDK_KEY_Down: case GDK_KEY_space: case GDK_KEY_Page_Down: r->turn(+1); return TRUE;
    case GDK_KEY_Left: case GDK_KEY_Up: case GDK_KEY_Page_Up: r->turn(-1); return TRUE;
    case GDK_KEY_Home: r->jumpToPage(0); return TRUE;
    case GDK_KEY_End: r->jumpToPage(r->engine.pageCount() - 1); return TRUE;
    default: return FALSE;
  }
}

// Click the left third to go back, the right third to go forward, the middle to show or hide the controls.
void clickCb(GtkGestureClick*, int, double x, double y, gpointer data) {
  Reader* r = static_cast<Reader*>(data);
  if (r->editingHl) return;  // a range being edited takes no clicks: Enter saves, Escape cancels
  if (r->ready() && (r->pending || r->hitHighlight(x, y))) {  // a highlight's popover, or dismissing a selection
    r->clearPending();
    return;
  }
  if (r->ready() && r->followLink(x, y)) return;  // a link takes the click wherever on the page it is
  double w = gtk_widget_get_width(r->area);
  if (x < w / 3) r->turn(-1);
  else if (x > 2 * w / 3) r->turn(+1);
  else r->toggleControls();
}

// Pointer near the top edge reveals the controls; any movement while they show keeps them up.
void motionCb(GtkEventControllerMotion*, double, double y, gpointer data) {
  Reader* r = static_cast<Reader*>(data);
  if (r->controlsShown()) r->armHide();
  else if (y < kTopZone) r->showControls();
}

// Mouse wheel: one turn per notch (with a short cooldown). Touchpad: one turn per flick, however
// long its scroll events keep coming, until the gesture ends.
gboolean scrollCb(GtkEventControllerScroll* c, double dx, double dy, gpointer data) {
  Reader* r = static_cast<Reader*>(data);
  if (!r->ready()) return FALSE;
  GdkEvent* ev = gtk_event_controller_get_current_event(GTK_EVENT_CONTROLLER(c));
  bool wheel = ev && gdk_scroll_event_get_unit(ev) == GDK_SCROLL_UNIT_WHEEL;
  if (wheel) {
    gint64 now = g_get_monotonic_time();
    if (now - r->lastWheel >= kWheelCooldownUs) {
      r->lastWheel = now;
      double d = std::fabs(dx) > std::fabs(dy) ? dx : dy;
      if (d != 0) r->turn(d > 0 ? +1 : -1);
    }
    return TRUE;
  }
  if (r->flickDone || r->dragBlocked) return TRUE;
  r->accX += dx;
  r->accY += dy;
  gint64 nowUs = g_get_monotonic_time();
  r->samples.emplace_back(nowUs, r->accX);
  while (r->samples.size() > 2 && nowUs - r->samples.front().first > kVelocityWindowUs) r->samples.erase(r->samples.begin());
  // A mostly horizontal swipe follows the fingers; the page turns when they lift past a third of the way.
  if (!r->dragging && std::fabs(r->accX) > kDragStart && std::fabs(r->accX) > 1.5 * std::fabs(r->accY)) {
    r->beginDrag(r->accX > 0 ? +1 : -1);
    if (r->dragBlocked) {  // nothing to drag (animations off, or at the end of the book): plain flick
      r->dragBlocked = false;
      r->flickDone = true;
      r->turn(r->accX > 0 ? +1 : -1);
      return TRUE;
    }
  }
  if (r->dragging) {
    double w = std::max(1, gtk_widget_get_width(r->area));
    r->dragProgress = std::clamp(r->dragDir * r->accX / (w * kDragFull), 0.0, 1.0);
    er_page_view_set_progress(r->view, r->dragProgress);
    return TRUE;
  }
  double a = std::fabs(r->accX) > std::fabs(r->accY) ? r->accX : r->accY;
  if (std::fabs(a) >= kFlickThreshold) {
    r->flickDone = true;
    r->turn(a > 0 ? +1 : -1);
  }
  return TRUE;
}

void scrollEndCb(GtkEventControllerScroll*, gpointer data) {
  Reader* r = static_cast<Reader*>(data);
  r->endDrag();
  r->samples.clear();
  r->accX = r->accY = 0;
  r->flickDone = false;
  r->dragBlocked = false;
}

// Touch screens: a quick horizontal swipe.
void swipeCb(GtkGestureSwipe*, double vx, double vy, gpointer data) {
  Reader* r = static_cast<Reader*>(data);
  if (std::fabs(vx) > 200 && std::fabs(vx) > 1.5 * std::fabs(vy)) r->turn(vx < 0 ? +1 : -1);
}

// ---- lifetime ----
// Mouse: drag across text to select it. A plain click or touch swipe still turns pages (the drag gesture
// claims the sequence only once the pointer has moved a few pixels). Touch: long-press selects a word.
void dragBeginCb(GtkGestureDrag* g, double x, double y, gpointer data) {
  Reader* r = static_cast<Reader*>(data);
  r->selecting = false;
  r->selX0 = x;
  r->selY0 = y;
  r->editHandle = 0;
  if (r->ready() && r->editingHl) {  // a handle of the range being edited: drag it, and select nothing
    if (int handle = r->hitEditHandle(x, y)) {
      r->beginEditDrag(handle);
      return;
    }
  }
  GdkDevice* dev = gtk_gesture_get_device(GTK_GESTURE(g));
  if (dev && gdk_device_get_source(dev) == GDK_SOURCE_TOUCHSCREEN) gtk_gesture_set_state(GTK_GESTURE(g), GTK_EVENT_SEQUENCE_DENIED);
}

void dragUpdateCb(GtkGestureDrag* g, double dx, double dy, gpointer data) {
  Reader* r = static_cast<Reader*>(data);
  if (!r->ready() || r->dragging) return;
  if (r->editHandle) {  // dragging a handle of the range being edited
    gtk_gesture_set_state(GTK_GESTURE(g), GTK_EVENT_SEQUENCE_CLAIMED);
    r->dragEditTo(r->selX0 + dx, r->selY0 + dy);
    return;
  }
  if (r->editingHl) return;  // no new selection while a range is being edited
  if (!r->selecting) {
    if (std::hypot(dx, dy) < 6) return;
    r->selecting = true;
    gtk_gesture_set_state(GTK_GESTURE(g), GTK_EVENT_SEQUENCE_CLAIMED);
  }
  int x1, y1, x2, y2;
  r->toPagePx(r->selX0, r->selY0, x1, y1);
  r->toPagePx(r->selX0 + dx, r->selY0 + dy, x2, y2);
  er::TextRange t;
  if (!r->engine.selectBetween(x1, y1, x2, y2, t)) return;
  if (r->pending && r->pending->start == t.start && r->pending->end == t.end) return;
  r->pending = t;
  r->rerender();
}

void dragEndCb(GtkGestureDrag*, double, double, gpointer data) {
  Reader* r = static_cast<Reader*>(data);
  if (r->editHandle) {  // the handle stays where it was dropped; Enter saves it
    r->editHandle = 0;
    return;
  }
  if (!r->selecting) return;
  r->selecting = false;
  r->openPending();
}

void longPressCb(GtkGestureLongPress*, double x, double y, gpointer data) {
  Reader* r = static_cast<Reader*>(data);
  if (!r->ready() || r->dragging || r->editingHl) return;
  int px, py;
  r->toPagePx(x, y, px, py);
  er::TextRange t;
  if (!r->engine.wordAt(px, py, t)) return;
  r->pending = t;
  r->rerender();
  r->openPending();
}

gboolean windowCloseRequest(GtkWindow* w, gpointer data) {
  Reader* r = static_cast<Reader*>(data);
  if (r->store && !gtk_window_is_fullscreen(w) && !gtk_window_is_maximized(w)) {
    int width = gtk_widget_get_width(GTK_WIDGET(w));
    int height = gtk_widget_get_height(GTK_WIDGET(w));
    if (width >= 320 && height >= 240) {
      r->store->setIntSetting("window_width", width);
      r->store->setIntSetting("window_height", height);
    }
  }
  return FALSE;
}

void windowDestroyed(GtkWidget*, gpointer data) {
  Reader* r = static_cast<Reader*>(data);
  r->flushPersistence();
  r->closed = true;
  r->invalidateBasePage();
  auto it = g_windows.find(r->key);
  if (it != g_windows.end() && it->second == r->window) g_windows.erase(it);
  if (g_windows.empty() && g_libraryHidden) {
    g_libraryHidden = false;
    library_window_restore();
  }
  if (r->resizeTimer) { g_source_remove(r->resizeTimer); r->resizeTimer = 0; }
  if (r->spinnerTimer) { g_source_remove(r->spinnerTimer); r->spinnerTimer = 0; }
  if (r->hideTimer) { g_source_remove(r->hideTimer); r->hideTimer = 0; }
  if (r->copiedTimer) { g_source_remove(r->copiedTimer); r->copiedTimer = 0; }
}

GtkWidget* centeredStatus(const char* icon, const char* title, const char* desc, GtkWidget** spinnerOut = nullptr) {
  GtkWidget* p = adw_status_page_new();
  if (icon) adw_status_page_set_icon_name(ADW_STATUS_PAGE(p), icon);
  adw_status_page_set_title(ADW_STATUS_PAGE(p), title);
  if (desc) adw_status_page_set_description(ADW_STATUS_PAGE(p), desc);
  if (spinnerOut) {
    GtkWidget* sp = gtk_spinner_new();
    gtk_widget_set_size_request(sp, 32, 32);
    gtk_spinner_set_spinning(GTK_SPINNER(sp), FALSE);
    adw_status_page_set_child(ADW_STATUS_PAGE(p), sp);
    *spinnerOut = sp;
  }
  gtk_widget_add_css_class(p, "background");
  return p;
}

}  // namespace

void reader_window_close(const std::string& path) {
  std::error_code ec;
  auto canon = std::filesystem::canonical(path, ec);
  auto it = g_windows.find(ec ? path : canon.string());
  if (it != g_windows.end()) gtk_window_destroy(GTK_WINDOW(it->second));
}

// One message however many books were refused at once.
static void showTooManyBooks() {
  static bool showing = false;
  if (showing || g_windows.empty()) return;
  showing = true;
  std::string body = std::to_string(kMaxOpenBooks) + " books are open, the most Pagewren can show at once. Close one to open another.";
  AdwDialog* d = adw_alert_dialog_new("Too many books open", body.c_str());
  adw_alert_dialog_add_responses(ADW_ALERT_DIALOG(d), "ok", "OK", nullptr);
  g_signal_connect(d, "closed", G_CALLBACK(+[](AdwDialog*, gpointer) { showing = false; }), nullptr);
  adw_dialog_present(d, g_windows.begin()->second);
}

GtkWidget* reader_window_open(GtkApplication* gapp, const std::string& path, er::Store* store) {
  std::error_code ec;
  auto canon = std::filesystem::canonical(path, ec);
  std::string key = ec ? path : canon.string();
  if (auto it = g_windows.find(key); it != g_windows.end()) {
    gtk_window_present(GTK_WINDOW(it->second));
    return it->second;
  }
  if (g_openReaders >= kMaxOpenBooks) {
    showTooManyBooks();
    return nullptr;
  }
  auto r = std::make_shared<Reader>();
  r->store = store;
  r->path = path;
  r->key = key;
  r->fontIdx = nearestFontIndex(kDefaultFont);
  if (store) {
    if (auto f = store->intSetting("font_px")) r->fontIdx = nearestFontIndex(*f);
    if (auto f = store->bookIntSetting(r->key, "font_px")) r->fontIdx = nearestFontIndex(*f);  // this book's own size
    if (auto t = store->bookIntSetting(r->key, "theme")) r->themeOverride = std::clamp(*t, 0, 3);
    if (auto st = store->bookState(r->key)) r->startPos = st->position;
  }

  r->window = adw_application_window_new(gapp);
  int defaultW = prefs().pageLayout == 2 ? kSpreadMinWidth * 2 : kSpreadMinWidth;
  int defaultH = 700;
  if (store) {
    if (auto w = store->intSetting("window_width"); w && *w >= 320) defaultW = *w;
    if (auto h = store->intSetting("window_height"); h && *h >= 240) defaultH = *h;
  }
  gtk_window_set_default_size(GTK_WINDOW(r->window), defaultW, defaultH);
  gtk_window_set_title(GTK_WINDOW(r->window), "Pagewren");

  // Page area, with "opening" and "error" pages laid over it. The area stays mapped so it gets
  // its size (and the first layout can start) while the "opening" page is showing.
  r->area = er_page_view_new();
  r->view = ER_PAGE_VIEW(r->area);
  er_page_view_set_background(r->view, prefs_theme_colors_for(r->effectiveTheme()).background);
  er_page_view_set_max_column(r->view, r->columnCap());
  er_page_view_set_resize_callback(r->view, resizeCb, r.get());
  er_page_view_set_width_callback(r->view, widthCb, r.get());

  r->loading = centeredStatus(nullptr, "Opening…", nullptr, &r->loadingSpinner);
  r->errorPage = centeredStatus("dialog-error-symbolic", "Could not open this book",
                                "The file may be damaged, DRM-protected or not a supported book.");
  gtk_widget_set_visible(r->errorPage, FALSE);
  GtkWidget* overlay = gtk_overlay_new();
  gtk_overlay_set_child(GTK_OVERLAY(overlay), r->area);
  gtk_overlay_add_overlay(GTK_OVERLAY(overlay), r->loading);
  gtk_overlay_add_overlay(GTK_OVERLAY(overlay), r->errorPage);

  // Header bar: contents button, title, page indicator.
  GtkWidget* header = adw_header_bar_new();
  GtkWidget* tocButton = gtk_toggle_button_new();
  gtk_button_set_icon_name(GTK_BUTTON(tocButton), "sidebar-show-symbolic");
  gtk_widget_set_tooltip_text(tocButton, "Contents (Ctrl+T)");
  adw_header_bar_pack_start(ADW_HEADER_BAR(header), tocButton);
  r->bmButton = gtk_toggle_button_new();
  gtk_button_set_icon_name(GTK_BUTTON(r->bmButton), "bookmark-new-symbolic");
  gtk_widget_set_tooltip_text(r->bmButton, "Bookmark this page (Ctrl+B)");
  g_signal_connect(r->bmButton, "toggled", G_CALLBACK(+[](GtkToggleButton*, gpointer d) {
    Reader* k = static_cast<Reader*>(d);
    if (!k->updatingBm) k->toggleBookmark();
  }), r.get());
  adw_header_bar_pack_start(ADW_HEADER_BAR(header), r->bmButton);
  r->backButton = gtk_button_new_from_icon_name("go-previous-symbolic");
  gtk_widget_set_tooltip_text(r->backButton, "Back to where you followed a link from (Alt+Left)");
  gtk_widget_set_visible(r->backButton, FALSE);
  g_signal_connect_swapped(r->backButton, "clicked", G_CALLBACK(+[](gpointer d) { static_cast<Reader*>(d)->linkGoBack(); }), r.get());
  adw_header_bar_pack_start(ADW_HEADER_BAR(header), r->backButton);
  r->title = ADW_WINDOW_TITLE(adw_window_title_new("Pagewren", ""));
  adw_header_bar_set_title_widget(ADW_HEADER_BAR(header), GTK_WIDGET(r->title));
  // The page indicator is a button: it opens the jump box (Ctrl+J) for a page number or a percentage.
  r->pageButton = gtk_menu_button_new();
  gtk_widget_add_css_class(r->pageButton, "flat");
  gtk_widget_add_css_class(r->pageButton, "numeric");
  gtk_widget_set_tooltip_text(r->pageButton, "Go to a page or percentage (Ctrl+J)");
  GtkWidget* jumpBox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
  gtk_widget_set_margin_top(jumpBox, 12);
  gtk_widget_set_margin_bottom(jumpBox, 12);
  gtk_widget_set_margin_start(jumpBox, 12);
  gtk_widget_set_margin_end(jumpBox, 12);
  GtkWidget* jumpHint = gtk_label_new("Go to page or percentage");
  gtk_widget_add_css_class(jumpHint, "dim-label");
  r->jumpEntry = gtk_entry_new();
  gtk_entry_set_placeholder_text(GTK_ENTRY(r->jumpEntry), "42 or 50%");
  gtk_editable_set_width_chars(GTK_EDITABLE(r->jumpEntry), 12);
  gtk_box_append(GTK_BOX(jumpBox), jumpHint);
  gtk_box_append(GTK_BOX(jumpBox), r->jumpEntry);
  GtkWidget* jumpPopover = gtk_popover_new();
  gtk_popover_set_child(GTK_POPOVER(jumpPopover), jumpBox);
  gtk_menu_button_set_popover(GTK_MENU_BUTTON(r->pageButton), jumpPopover);
  g_signal_connect(r->jumpEntry, "activate", G_CALLBACK(+[](GtkEntry*, gpointer d) {
    static_cast<Reader*>(d)->jumpFromEntry();
  }), r.get());
  g_signal_connect(r->jumpEntry, "changed", G_CALLBACK(+[](GtkEditable* e, gpointer) {
    gtk_widget_remove_css_class(GTK_WIDGET(e), "error");
  }), nullptr);
  g_signal_connect(jumpPopover, "closed", G_CALLBACK(+[](GtkPopover*, gpointer d) {
    Reader* k = static_cast<Reader*>(d);
    gtk_editable_set_text(GTK_EDITABLE(k->jumpEntry), "");
    gtk_widget_remove_css_class(k->jumpEntry, "error");
  }), r.get());
  adw_header_bar_pack_end(ADW_HEADER_BAR(header), r->pageButton);
  // This book's theme: the app setting, or one theme for this book alone.
  r->themeButton = gtk_menu_button_new();
  gtk_menu_button_set_icon_name(GTK_MENU_BUTTON(r->themeButton), "preferences-desktop-theme-symbolic");
  gtk_widget_set_tooltip_text(r->themeButton, "Theme for this book");
  GtkWidget* themeBox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
  gtk_widget_set_margin_top(themeBox, 12);
  gtk_widget_set_margin_bottom(themeBox, 12);
  gtk_widget_set_margin_start(themeBox, 12);
  gtk_widget_set_margin_end(themeBox, 12);
  GtkWidget* themeHint = gtk_label_new("Theme for this book");
  gtk_widget_add_css_class(themeHint, "dim-label");
  gtk_box_append(GTK_BOX(themeBox), themeHint);
  static const char* const kThemeNames[] = {"App setting", "Follow system", "Light", "Dark", "Sepia"};
  GtkWidget* group = nullptr;
  for (int i = 0; i < 5; ++i) {
    GtkWidget* check = gtk_check_button_new_with_label(kThemeNames[i]);
    if (group) gtk_check_button_set_group(GTK_CHECK_BUTTON(check), GTK_CHECK_BUTTON(group));
    else group = check;
    g_object_set_data(G_OBJECT(check), "theme", GINT_TO_POINTER(i - 1));
    g_signal_connect(check, "toggled", G_CALLBACK(+[](GtkCheckButton* b, gpointer d) {
      if (!gtk_check_button_get_active(b)) return;
      Reader* k = static_cast<Reader*>(d);
      int v = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(b), "theme"));
      if (v != k->themeOverride) k->setThemeOverride(v);
    }), r.get());
    gtk_box_append(GTK_BOX(themeBox), check);
    r->themeChecks.push_back(check);
  }
  GtkWidget* themePopover = gtk_popover_new();
  gtk_popover_set_child(GTK_POPOVER(themePopover), themeBox);
  gtk_menu_button_set_popover(GTK_MENU_BUTTON(r->themeButton), themePopover);
  g_signal_connect(r->themeButton, "notify::active", G_CALLBACK(+[](GObject* o, GParamSpec*, gpointer d) {
    if (gtk_menu_button_get_active(GTK_MENU_BUTTON(o))) static_cast<Reader*>(d)->syncThemeChecks();
  }), r.get());
  adw_header_bar_pack_end(ADW_HEADER_BAR(header), r->themeButton);
  GtkWidget* prefsButton = gtk_button_new_from_icon_name("preferences-system-symbolic");
  gtk_widget_set_tooltip_text(prefsButton, "Preferences (Ctrl+,)");
  g_signal_connect_swapped(prefsButton, "clicked", G_CALLBACK(+[](gpointer d) {
    Reader* k = static_cast<Reader*>(d);
    preferences_show(k->window, k->store);
  }), r.get());
  adw_header_bar_pack_end(ADW_HEADER_BAR(header), prefsButton);
  r->fullscreenButton = gtk_button_new_from_icon_name("view-fullscreen-symbolic");
  gtk_widget_set_tooltip_text(r->fullscreenButton, "Fullscreen (F11)");
  g_signal_connect_swapped(r->fullscreenButton, "clicked", G_CALLBACK(+[](gpointer d) { static_cast<Reader*>(d)->toggleFullscreen(); }), r.get());
  g_signal_connect(r->window, "notify::fullscreened", G_CALLBACK(+[](GObject* w, GParamSpec*, gpointer d) {
    Reader* k = static_cast<Reader*>(d);
    bool full = gtk_window_is_fullscreen(GTK_WINDOW(w));
    gtk_button_set_icon_name(GTK_BUTTON(k->fullscreenButton), full ? "view-restore-symbolic" : "view-fullscreen-symbolic");
    gtk_widget_set_tooltip_text(k->fullscreenButton, full ? "Leave fullscreen (F11)" : "Fullscreen (F11)");
  }), r.get());
  adw_header_bar_pack_end(ADW_HEADER_BAR(header), r->fullscreenButton);
  // The header floats over the page and hides while reading. The page keeps its size either way
  // (a resize would mean re-laying out the whole book).
  GtkEventController* headerMotion = gtk_event_controller_motion_new();
  g_signal_connect_swapped(headerMotion, "enter", G_CALLBACK(+[](gpointer d) { Reader* k = static_cast<Reader*>(d); k->overHeader = true; }), r.get());
  g_signal_connect_swapped(headerMotion, "leave", G_CALLBACK(+[](gpointer d) { Reader* k = static_cast<Reader*>(d); k->overHeader = false; k->armHide(); }), r.get());
  gtk_widget_add_controller(header, headerMotion);
  GtkWidget* content = adw_toolbar_view_new();
  r->toolbar = content;
  adw_toolbar_view_set_extend_content_to_top_edge(ADW_TOOLBAR_VIEW(content), TRUE);
  adw_toolbar_view_set_top_bar_style(ADW_TOOLBAR_VIEW(content), ADW_TOOLBAR_RAISED);
  adw_toolbar_view_add_top_bar(ADW_TOOLBAR_VIEW(content), header);
  adw_toolbar_view_set_content(ADW_TOOLBAR_VIEW(content), overlay);

  // Bottom bars: the find bar (Ctrl+F) and the bar for editing a highlight's range share one box, and each
  // shows only while in use. Bottom bars do not hide with the header, so a search stays on screen.
  GtkWidget* bottom = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
  r->findEntry = gtk_search_entry_new();
  gtk_widget_set_hexpand(r->findEntry, TRUE);
  gtk_search_entry_set_placeholder_text(GTK_SEARCH_ENTRY(r->findEntry), "Find in book");
  GtkWidget* prevMatch = gtk_button_new_from_icon_name("go-up-symbolic");
  gtk_widget_set_tooltip_text(prevMatch, "Previous match (Shift+Enter)");
  GtkWidget* nextMatch = gtk_button_new_from_icon_name("go-down-symbolic");
  gtk_widget_set_tooltip_text(nextMatch, "Next match (Enter)");
  r->findLabel = gtk_label_new("");
  gtk_widget_add_css_class(r->findLabel, "dim-label");
  gtk_widget_add_css_class(r->findLabel, "numeric");
  GtkWidget* findRow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
  gtk_widget_set_margin_start(findRow, 12);
  gtk_widget_set_margin_end(findRow, 12);
  gtk_widget_set_margin_top(findRow, 6);
  gtk_widget_set_margin_bottom(findRow, 6);
  gtk_box_append(GTK_BOX(findRow), r->findEntry);
  gtk_box_append(GTK_BOX(findRow), prevMatch);
  gtk_box_append(GTK_BOX(findRow), nextMatch);
  gtk_box_append(GTK_BOX(findRow), r->findLabel);
  r->findBar = gtk_search_bar_new();
  gtk_search_bar_set_child(GTK_SEARCH_BAR(r->findBar), findRow);
  gtk_search_bar_connect_entry(GTK_SEARCH_BAR(r->findBar), GTK_EDITABLE(r->findEntry));
  gtk_box_append(GTK_BOX(bottom), r->findBar);
  g_signal_connect(r->findEntry, "search-changed", G_CALLBACK(+[](GtkSearchEntry*, gpointer d) {
    static_cast<Reader*>(d)->findIncremental();
  }), r.get());
  g_signal_connect(r->findEntry, "activate", G_CALLBACK(+[](GtkSearchEntry*, gpointer d) {
    static_cast<Reader*>(d)->findStep(true);
  }), r.get());
  // Shift+Enter goes back. A capture-phase controller sees it before the entry turns it into "activate".
  GtkEventController* findKeys = gtk_event_controller_key_new();
  gtk_event_controller_set_propagation_phase(findKeys, GTK_PHASE_CAPTURE);
  g_signal_connect(findKeys, "key-pressed", G_CALLBACK(+[](GtkEventControllerKey*, guint key, guint, GdkModifierType mods, gpointer d) -> gboolean {
    if ((key == GDK_KEY_Return || key == GDK_KEY_KP_Enter) && (mods & GDK_SHIFT_MASK)) {
      static_cast<Reader*>(d)->findStep(false);
      return TRUE;
    }
    return FALSE;
  }), r.get());
  gtk_widget_add_controller(r->findEntry, findKeys);
  g_signal_connect_swapped(prevMatch, "clicked", G_CALLBACK(+[](gpointer d) { static_cast<Reader*>(d)->findStep(false); }), r.get());
  g_signal_connect_swapped(nextMatch, "clicked", G_CALLBACK(+[](gpointer d) { static_cast<Reader*>(d)->findStep(true); }), r.get());
  g_signal_connect(r->findBar, "notify::search-mode-enabled", G_CALLBACK(+[](GObject*, GParamSpec*, gpointer d) {
    Reader* k = static_cast<Reader*>(d);
    if (!k->findActive()) k->closeFind();
  }), r.get());

  r->editBar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
  gtk_widget_set_margin_start(r->editBar, 12);
  gtk_widget_set_margin_end(r->editBar, 12);
  gtk_widget_set_margin_top(r->editBar, 6);
  gtk_widget_set_margin_bottom(r->editBar, 6);
  GtkWidget* editHint = gtk_label_new("Drag a handle to change the highlight. Enter saves, Escape cancels.");
  gtk_label_set_wrap(GTK_LABEL(editHint), TRUE);
  gtk_widget_set_hexpand(editHint, TRUE);
  gtk_widget_set_halign(editHint, GTK_ALIGN_START);
  GtkWidget* editCancel = gtk_button_new_with_label("Cancel");
  GtkWidget* editSave = gtk_button_new_with_label("Save");
  gtk_widget_add_css_class(editSave, "suggested-action");
  g_signal_connect_swapped(editCancel, "clicked", G_CALLBACK(+[](gpointer d) { static_cast<Reader*>(d)->cancelEdit(); }), r.get());
  g_signal_connect_swapped(editSave, "clicked", G_CALLBACK(+[](gpointer d) { static_cast<Reader*>(d)->saveEdit(); }), r.get());
  gtk_box_append(GTK_BOX(r->editBar), editHint);
  gtk_box_append(GTK_BOX(r->editBar), editCancel);
  gtk_box_append(GTK_BOX(r->editBar), editSave);
  gtk_widget_set_visible(r->editBar, FALSE);
  gtk_box_append(GTK_BOX(bottom), r->editBar);
  adw_toolbar_view_add_bottom_bar(ADW_TOOLBAR_VIEW(content), bottom);

  // Sidebar: docked, not an overlay, with Contents and Bookmarks tabs. Opening it narrows the area
  // beside it; the page is a capped, centred column, so in any window wide enough for both the
  // column just shifts and nothing is re-laid out.
  r->tocList = gtk_list_box_new();
  gtk_widget_add_css_class(r->tocList, "navigation-sidebar");
  g_signal_connect(r->tocList, "row-activated", G_CALLBACK(tocRowActivated), r.get());
  GtkWidget* tocScroller = gtk_scrolled_window_new();
  gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(tocScroller), r->tocList);
  gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(tocScroller), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);

  r->bmList = gtk_list_box_new();
  gtk_widget_add_css_class(r->bmList, "navigation-sidebar");
  g_signal_connect(r->bmList, "row-activated", G_CALLBACK(bookmarkActivated), r.get());
  GtkWidget* bmScroller = gtk_scrolled_window_new();
  gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(bmScroller), r->bmList);
  gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(bmScroller), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
  GtkWidget* bmEmpty = adw_status_page_new();
  adw_status_page_set_icon_name(ADW_STATUS_PAGE(bmEmpty), "user-bookmarks-symbolic");
  adw_status_page_set_title(ADW_STATUS_PAGE(bmEmpty), "No bookmarks");
  adw_status_page_set_description(ADW_STATUS_PAGE(bmEmpty), "Press Ctrl+B to bookmark this page.");
  gtk_widget_add_css_class(bmEmpty, "compact");
  r->bmStack = gtk_stack_new();
  gtk_stack_add_named(GTK_STACK(r->bmStack), bmEmpty, "empty");
  gtk_stack_add_named(GTK_STACK(r->bmStack), bmScroller, "list");

  r->hlList = gtk_list_box_new();
  gtk_widget_add_css_class(r->hlList, "navigation-sidebar");
  g_signal_connect(r->hlList, "row-activated", G_CALLBACK(noteActivated), r.get());
  GtkWidget* hlScroller = gtk_scrolled_window_new();
  gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(hlScroller), r->hlList);
  gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(hlScroller), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
  GtkWidget* hlEmpty = adw_status_page_new();
  adw_status_page_set_icon_name(ADW_STATUS_PAGE(hlEmpty), "document-edit-symbolic");
  adw_status_page_set_title(ADW_STATUS_PAGE(hlEmpty), "No highlights");
  adw_status_page_set_description(ADW_STATUS_PAGE(hlEmpty), "Drag across text to highlight it or add a note.");
  gtk_widget_add_css_class(hlEmpty, "compact");
  r->hlStack = gtk_stack_new();
  gtk_stack_add_named(GTK_STACK(r->hlStack), hlEmpty, "empty");
  gtk_stack_add_named(GTK_STACK(r->hlStack), hlScroller, "list");

  AdwViewStack* tabs = ADW_VIEW_STACK(adw_view_stack_new());
  adw_view_stack_add_titled_with_icon(tabs, tocScroller, "contents", "Contents", "view-list-symbolic");
  adw_view_stack_add_titled_with_icon(tabs, r->bmStack, "bookmarks", "Bookmarks", "user-bookmarks-symbolic");
  // The notes list, with its export buttons underneath.
  r->exportCopy = gtk_button_new_with_label("Copy all");
  gtk_widget_set_tooltip_text(r->exportCopy, "Copy every highlight and note as Markdown");
  r->exportSave = gtk_button_new_with_label("Save as…");
  gtk_widget_set_tooltip_text(r->exportSave, "Save every highlight and note as a Markdown file");
  gtk_widget_set_sensitive(r->exportCopy, FALSE);
  gtk_widget_set_sensitive(r->exportSave, FALSE);
  g_signal_connect_swapped(r->exportCopy, "clicked", G_CALLBACK(+[](gpointer d) { static_cast<Reader*>(d)->exportToClipboard(); }), r.get());
  g_signal_connect_swapped(r->exportSave, "clicked", G_CALLBACK(+[](gpointer d) { static_cast<Reader*>(d)->exportToFile(); }), r.get());
  GtkWidget* exportRow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
  gtk_box_set_homogeneous(GTK_BOX(exportRow), TRUE);
  gtk_widget_set_margin_start(exportRow, 8);
  gtk_widget_set_margin_end(exportRow, 8);
  gtk_widget_set_margin_top(exportRow, 6);
  gtk_widget_set_margin_bottom(exportRow, 8);
  gtk_box_append(GTK_BOX(exportRow), r->exportCopy);
  gtk_box_append(GTK_BOX(exportRow), r->exportSave);
  GtkWidget* notesPage = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
  gtk_widget_set_vexpand(r->hlStack, TRUE);
  gtk_box_append(GTK_BOX(notesPage), r->hlStack);
  gtk_box_append(GTK_BOX(notesPage), exportRow);
  adw_view_stack_add_titled_with_icon(tabs, notesPage, "notes", "Notes", "document-edit-symbolic");
  r->sideStack = GTK_WIDGET(tabs);
  GtkWidget* switcher = adw_view_switcher_new();
  adw_view_switcher_set_stack(ADW_VIEW_SWITCHER(switcher), tabs);
  // Three tabs do not fit with labels in a 300 px sidebar: icons only, with the names as tooltips.
  adw_view_switcher_set_policy(ADW_VIEW_SWITCHER(switcher), ADW_VIEW_SWITCHER_POLICY_NARROW);
  GtkWidget* sideHeader = adw_header_bar_new();
  adw_header_bar_set_title_widget(ADW_HEADER_BAR(sideHeader), switcher);
  adw_header_bar_set_show_end_title_buttons(ADW_HEADER_BAR(sideHeader), FALSE);
  r->side = adw_toolbar_view_new();
  adw_toolbar_view_add_top_bar(ADW_TOOLBAR_VIEW(r->side), sideHeader);
  adw_toolbar_view_set_content(ADW_TOOLBAR_VIEW(r->side), r->sideStack);

  r->split = adw_overlay_split_view_new();
  adw_overlay_split_view_set_collapsed(ADW_OVERLAY_SPLIT_VIEW(r->split), FALSE);
  adw_overlay_split_view_set_sidebar(ADW_OVERLAY_SPLIT_VIEW(r->split), r->side);
  adw_overlay_split_view_set_content(ADW_OVERLAY_SPLIT_VIEW(r->split), content);
  adw_overlay_split_view_set_min_sidebar_width(ADW_OVERLAY_SPLIT_VIEW(r->split), 300);
  adw_overlay_split_view_set_max_sidebar_width(ADW_OVERLAY_SPLIT_VIEW(r->split), 340);
  g_object_bind_property(tocButton, "active", r->split, "show-sidebar", static_cast<GBindingFlags>(G_BINDING_BIDIRECTIONAL | G_BINDING_SYNC_CREATE));
  g_signal_connect(r->split, "notify::show-sidebar", G_CALLBACK(sidebarToggled), r.get());
  adw_application_window_set_content(ADW_APPLICATION_WINDOW(r->window), r->split);

  // Input.
  GtkEventController* keys = gtk_event_controller_key_new();
  g_signal_connect(keys, "key-pressed", G_CALLBACK(keyCb), r.get());
  gtk_widget_add_controller(r->window, keys);
  GtkGesture* click = gtk_gesture_click_new();
  gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(click), GDK_BUTTON_PRIMARY);
  g_signal_connect(click, "released", G_CALLBACK(clickCb), r.get());
  gtk_widget_add_controller(r->area, GTK_EVENT_CONTROLLER(click));
  GtkEventController* motion = gtk_event_controller_motion_new();
  g_signal_connect(motion, "motion", G_CALLBACK(motionCb), r.get());
  gtk_widget_add_controller(r->area, motion);
  GtkEventController* scroll = gtk_event_controller_scroll_new(GTK_EVENT_CONTROLLER_SCROLL_BOTH_AXES);
  g_signal_connect(scroll, "scroll", G_CALLBACK(scrollCb), r.get());
  g_signal_connect(scroll, "scroll-end", G_CALLBACK(scrollEndCb), r.get());
  gtk_widget_add_controller(r->area, scroll);
  GtkGesture* drag = gtk_gesture_drag_new();
  gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(drag), GDK_BUTTON_PRIMARY);
  g_signal_connect(drag, "drag-begin", G_CALLBACK(dragBeginCb), r.get());
  g_signal_connect(drag, "drag-update", G_CALLBACK(dragUpdateCb), r.get());
  g_signal_connect(drag, "drag-end", G_CALLBACK(dragEndCb), r.get());
  gtk_widget_add_controller(r->area, GTK_EVENT_CONTROLLER(drag));
  GtkGesture* press = gtk_gesture_long_press_new();
  gtk_gesture_single_set_touch_only(GTK_GESTURE_SINGLE(press), TRUE);
  g_signal_connect(press, "pressed", G_CALLBACK(longPressCb), r.get());
  gtk_widget_add_controller(r->area, GTK_EVENT_CONTROLLER(press));
  GtkGesture* swipe = gtk_gesture_swipe_new();
  gtk_gesture_single_set_touch_only(GTK_GESTURE_SINGLE(swipe), TRUE);
  g_signal_connect(swipe, "swipe", G_CALLBACK(swipeCb), r.get());
  gtk_widget_add_controller(r->area, GTK_EVENT_CONTROLLER(swipe));

  // The window owns a reference to the reader; a running layout job holds another.
  g_object_set_data_full(G_OBJECT(r->window), "reader", new std::shared_ptr<Reader>(r),
                         [](gpointer p) { delete static_cast<std::shared_ptr<Reader>*>(p); });
  g_signal_connect(r->window, "close-request", G_CALLBACK(windowCloseRequest), r.get());
  g_signal_connect(r->window, "destroy", G_CALLBACK(windowDestroyed), r.get());
  g_signal_connect(r->window, "realize", G_CALLBACK(windowRealized), nullptr);

  g_windows[r->key] = r->window;
  gtk_window_present(GTK_WINDOW(r->window));
  if (library_window_hide()) g_libraryHidden = true;  // no library behind the page while reading
  gtk_widget_grab_focus(r->area);
  r->showControls();  // visible for a few seconds so people see them, then they hide
  return r->window;
}

void reader_prefs_changed() {
  for (auto& entry : g_windows) {
    auto* sp = static_cast<std::shared_ptr<Reader>*>(g_object_get_data(G_OBJECT(entry.second), "reader"));
    if (sp) (*sp)->prefsChanged();
  }
}
