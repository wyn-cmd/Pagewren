// SPDX-License-Identifier: GPL-3.0-or-later
// One reader window. Threading: the engine is only touched by the worker while `busy`, and only by
// the main thread otherwise. Every handler that uses the engine returns early while busy.
#include "reader.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <map>
#include <memory>
#include <vector>

#include "engine.h"
#include "store.h"

namespace {

constexpr int kFontLadder[] = {14, 16, 18, 20, 22, 24, 26, 28, 32, 36, 40, 48};  // CSS px
constexpr int kFontCount = sizeof(kFontLadder) / sizeof(kFontLadder[0]);
constexpr int kDefaultFont = 22;
constexpr int kMarginPx = 48;
constexpr guint kResizeDebounceMs = 150;  // one-shot, armed only while the window is being resized
constexpr guint kSpinnerDelayMs = 250;    // show "busy" only if layout takes longer than this
constexpr gint64 kWheelCooldownUs = 150 * 1000;
constexpr double kFlickThreshold = 40;  // accumulated touchpad scroll units that count as one flick

int nearestFontIndex(int px) {
  int best = 0;
  for (int i = 1; i < kFontCount; ++i)
    if (std::abs(kFontLadder[i] - px) < std::abs(kFontLadder[best] - px)) best = i;
  return best;
}

// Open reader windows by canonical book path.
std::map<std::string, GtkWidget*> g_windows;

struct Want {
  int w = 0, h = 0, font = 0, margin = 0;
  bool operator==(const Want& o) const { return w == o.w && h == o.h && font == o.font && margin == o.margin; }
  bool operator!=(const Want& o) const { return !(*this == o); }
};

struct Reader : std::enable_shared_from_this<Reader> {
  er::Engine engine;
  er::PageImage page;
  er::Store* store = nullptr;
  std::string path;       // as given
  std::string key;        // canonical path: the database key
  std::string startPos;   // saved position to restore on first open
  std::vector<er::TocEntry> toc;
  bool tocBuilt = false;

  GtkWidget *window = nullptr, *area = nullptr, *split = nullptr, *tocList = nullptr, *pageLabel = nullptr;
  GtkWidget *loading = nullptr, *errorPage = nullptr;
  AdwWindowTitle* title = nullptr;

  bool closed = false, busy = false, opened = false;
  int scale = 1;
  int fontIdx = 4;
  Want want, applied;
  guint resizeTimer = 0, spinnerTimer = 0;
  gint64 lastWheel = 0;
  double accX = 0, accY = 0;
  bool flickDone = false;

  bool ready() const { return opened && !busy && !closed; }

  // ---- state ----
  void saveState() {
    if (!store || !opened) return;
    int pages = engine.pageCount();
    double progress = pages > 1 ? double(engine.currentPage()) / (pages - 1) : 0;
    store->saveBookState(key, {engine.position(), progress});
  }

  void updatePageLabel() {
    std::string s = std::to_string(engine.currentPage() + 1) + " / " + std::to_string(engine.pageCount());
    gtk_label_set_text(GTK_LABEL(pageLabel), s.c_str());
  }

  void rerender() {
    engine.render(page);
    updatePageLabel();
    gtk_widget_queue_draw(area);
  }

  void afterMove() {
    rerender();
    saveState();
  }

  void turn(int dir) {
    if (!ready()) return;
    if (dir > 0 ? engine.nextPage() : engine.prevPage()) afterMove();
  }

  void jumpToPage(int p) {
    if (!ready()) return;
    engine.goToPage(p);
    afterMove();
  }

  // ---- layout on a worker thread ----
  void setBusyUi(bool on, const char* text) {
    if (on) {
      adw_status_page_set_title(ADW_STATUS_PAGE(loading), text);
      gtk_widget_set_visible(loading, TRUE);
    } else {
      gtk_widget_set_visible(loading, FALSE);
    }
  }

  void changeFont(int idx) {
    idx = std::max(0, std::min(idx, kFontCount - 1));
    if (idx == fontIdx) return;
    fontIdx = idx;
    if (store) store->setIntSetting("font_px", kFontLadder[fontIdx]);
    want.font = kFontLadder[fontIdx] * scale;
    pump();
  }

  void pump();  // defined below: needs the task callbacks

  // ---- table of contents ----
  void buildToc();
  void selectCurrentChapter();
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
    er::EngineSettings s;
    s.fontSizePx = j->want.font;
    s.marginPx = j->want.margin;
    j->ok = r.engine.open(r.path, j->want.w, j->want.h, s);
    if (j->ok) {
      r.engine.pageCount();  // forces whole-book layout here, not on the UI thread
      if (!j->startPos.empty()) r.engine.goToPosition(j->startPos);
    }
  } else {
    r.engine.apply(j->want.w, j->want.h, j->want.font, j->want.margin);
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
    std::string t = r->engine.title();
    if (t.empty()) t = std::filesystem::path(r->path).stem().string();
    adw_window_title_set_title(r->title, t.c_str());
    adw_window_title_set_subtitle(r->title, r->engine.author().c_str());
    gtk_window_set_title(GTK_WINDOW(r->window), t.c_str());
  }
  r->applied = j->want;
  r->tocBuilt = false;  // page numbers in the TOC belong to the old layout
  if (r->want != r->applied) { r->pump(); return; }
  r->rerender();
  r->saveState();
  if (adw_overlay_split_view_get_show_sidebar(ADW_OVERLAY_SPLIT_VIEW(r->split))) r->buildToc();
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
  adw_overlay_split_view_set_show_sidebar(ADW_OVERLAY_SPLIT_VIEW(r->split), FALSE);
  if (r->engine.goToPosition(r->toc[i].position)) r->afterMove();
  gtk_widget_grab_focus(r->area);
}

void Reader::buildToc() {
  if (!ready()) return;
  if (!tocBuilt) {
    toc = engine.toc();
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
  gtk_widget_grab_focus(GTK_WIDGET(row));  // scrolls it into view
}

void sidebarToggled(GObject*, GParamSpec*, gpointer data) {
  Reader* r = static_cast<Reader*>(data);
  bool shown = adw_overlay_split_view_get_show_sidebar(ADW_OVERLAY_SPLIT_VIEW(r->split));
  if (shown) r->buildToc();
  else gtk_widget_grab_focus(r->area);
}

// ---- drawing and sizing ----
void drawCb(GtkDrawingArea*, cairo_t* cr, int, int, gpointer data) {
  Reader* r = static_cast<Reader*>(data);
  if (r->page.pixels.empty()) return;
  cairo_surface_t* s = cairo_image_surface_create_for_data(r->page.pixels.data(), CAIRO_FORMAT_RGB24, r->page.width,
                                                           r->page.height, r->page.stride);
  cairo_surface_set_device_scale(s, r->scale, r->scale);
  cairo_set_source_surface(cr, s, 0, 0);
  cairo_paint(cr);
  cairo_surface_destroy(s);
}

gboolean resizeTimerCb(gpointer data) {
  Reader* r = static_cast<Reader*>(data);
  r->resizeTimer = 0;
  r->pump();
  return G_SOURCE_REMOVE;
}

void resizeCb(GtkDrawingArea* area, int w, int h, gpointer data) {
  Reader* r = static_cast<Reader*>(data);
  r->scale = gtk_widget_get_scale_factor(GTK_WIDGET(area));
  r->want = {w * r->scale, h * r->scale, kFontLadder[r->fontIdx] * r->scale, kMarginPx * r->scale};
  if (!r->opened && !r->busy) {
    r->pump();  // first open: no reason to wait
    return;
  }
  // Re-layout is whole-book work: wait until the user stops dragging the window edge.
  if (r->resizeTimer) g_source_remove(r->resizeTimer);
  r->resizeTimer = g_timeout_add(kResizeDebounceMs, resizeTimerCb, r);
}

// ---- input ----
gboolean keyCb(GtkEventControllerKey*, guint key, guint, GdkModifierType mods, gpointer data) {
  Reader* r = static_cast<Reader*>(data);
  AdwOverlaySplitView* split = ADW_OVERLAY_SPLIT_VIEW(r->split);
  bool ctrl = mods & GDK_CONTROL_MASK;
  if (ctrl && (key == GDK_KEY_t || key == GDK_KEY_T)) {
    adw_overlay_split_view_set_show_sidebar(split, !adw_overlay_split_view_get_show_sidebar(split));
    return TRUE;
  }
  if (adw_overlay_split_view_get_show_sidebar(split)) {
    if (key == GDK_KEY_Escape) {
      adw_overlay_split_view_set_show_sidebar(split, FALSE);
      return TRUE;
    }
    return FALSE;  // let the list handle arrows and Enter
  }
  if (!r->ready()) return FALSE;
  if (ctrl) {
    switch (key) {
      case GDK_KEY_plus: case GDK_KEY_equal: case GDK_KEY_KP_Add: r->changeFont(r->fontIdx + 1); return TRUE;
      case GDK_KEY_minus: case GDK_KEY_KP_Subtract: r->changeFont(r->fontIdx - 1); return TRUE;
      case GDK_KEY_0: case GDK_KEY_KP_0: r->changeFont(nearestFontIndex(kDefaultFont)); return TRUE;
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

// Click the left third to go back, the right third to go forward. The middle is kept free for the
// controls toggle (milestone 4).
void clickCb(GtkGestureClick*, int, double x, double, gpointer data) {
  Reader* r = static_cast<Reader*>(data);
  double w = gtk_widget_get_width(r->area);
  if (x < w / 3) r->turn(-1);
  else if (x > 2 * w / 3) r->turn(+1);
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
  if (r->flickDone) return TRUE;
  r->accX += dx;
  r->accY += dy;
  double a = std::fabs(r->accX) > std::fabs(r->accY) ? r->accX : r->accY;
  if (std::fabs(a) >= kFlickThreshold) {
    r->flickDone = true;
    r->turn(a > 0 ? +1 : -1);
  }
  return TRUE;
}

void scrollEndCb(GtkEventControllerScroll*, gpointer data) {
  Reader* r = static_cast<Reader*>(data);
  r->accX = r->accY = 0;
  r->flickDone = false;
}

// Touch screens: a quick horizontal swipe.
void swipeCb(GtkGestureSwipe*, double vx, double vy, gpointer data) {
  Reader* r = static_cast<Reader*>(data);
  if (std::fabs(vx) > 200 && std::fabs(vx) > 1.5 * std::fabs(vy)) r->turn(vx < 0 ? +1 : -1);
}

// ---- lifetime ----
void windowDestroyed(GtkWidget*, gpointer data) {
  Reader* r = static_cast<Reader*>(data);
  r->closed = true;
  auto it = g_windows.find(r->key);
  if (it != g_windows.end() && it->second == r->window) g_windows.erase(it);
  if (r->resizeTimer) { g_source_remove(r->resizeTimer); r->resizeTimer = 0; }
  if (r->spinnerTimer) { g_source_remove(r->spinnerTimer); r->spinnerTimer = 0; }
}

GtkWidget* centeredStatus(const char* icon, const char* title, const char* desc, bool spinner) {
  GtkWidget* p = adw_status_page_new();
  if (icon) adw_status_page_set_icon_name(ADW_STATUS_PAGE(p), icon);
  adw_status_page_set_title(ADW_STATUS_PAGE(p), title);
  if (desc) adw_status_page_set_description(ADW_STATUS_PAGE(p), desc);
  if (spinner) {
    GtkWidget* sp = gtk_spinner_new();
    gtk_widget_set_size_request(sp, 32, 32);
    gtk_spinner_set_spinning(GTK_SPINNER(sp), TRUE);
    adw_status_page_set_child(ADW_STATUS_PAGE(p), sp);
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

GtkWidget* reader_window_open(GtkApplication* gapp, const std::string& path, er::Store* store) {
  std::error_code ec;
  auto canon = std::filesystem::canonical(path, ec);
  std::string key = ec ? path : canon.string();
  if (auto it = g_windows.find(key); it != g_windows.end()) {
    gtk_window_present(GTK_WINDOW(it->second));
    return it->second;
  }
  auto r = std::make_shared<Reader>();
  r->store = store;
  r->path = path;
  r->key = key;
  r->fontIdx = nearestFontIndex(kDefaultFont);
  if (store) {
    if (auto f = store->intSetting("font_px")) r->fontIdx = nearestFontIndex(*f);
    if (auto st = store->bookState(r->key)) r->startPos = st->position;
  }

  r->window = adw_application_window_new(gapp);
  gtk_window_set_default_size(GTK_WINDOW(r->window), 900, 700);
  gtk_window_set_title(GTK_WINDOW(r->window), "Pagewren");

  // Page area, with "opening" and "error" pages laid over it. The area stays mapped so it gets
  // its size (and the first layout can start) while the "opening" page is showing.
  r->area = gtk_drawing_area_new();
  gtk_widget_set_hexpand(r->area, TRUE);
  gtk_widget_set_vexpand(r->area, TRUE);
  gtk_widget_set_focusable(r->area, TRUE);
  gtk_drawing_area_set_draw_func(GTK_DRAWING_AREA(r->area), drawCb, r.get(), nullptr);
  g_signal_connect(r->area, "resize", G_CALLBACK(resizeCb), r.get());

  r->loading = centeredStatus(nullptr, "Opening…", nullptr, true);
  r->errorPage = centeredStatus("dialog-error-symbolic", "Could not open this book",
                                "The file may be damaged, DRM-protected or not an EPUB.", false);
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
  r->title = ADW_WINDOW_TITLE(adw_window_title_new("Pagewren", ""));
  adw_header_bar_set_title_widget(ADW_HEADER_BAR(header), GTK_WIDGET(r->title));
  r->pageLabel = gtk_label_new("");
  gtk_widget_add_css_class(r->pageLabel, "dim-label");
  gtk_widget_add_css_class(r->pageLabel, "numeric");
  adw_header_bar_pack_end(ADW_HEADER_BAR(header), r->pageLabel);
  GtkWidget* content = adw_toolbar_view_new();
  adw_toolbar_view_add_top_bar(ADW_TOOLBAR_VIEW(content), header);
  adw_toolbar_view_set_content(ADW_TOOLBAR_VIEW(content), overlay);

  // Sidebar. Collapsed (overlay) mode on purpose: showing it must not resize the page, because a
  // resize means re-laying out the whole book.
  r->tocList = gtk_list_box_new();
  gtk_widget_add_css_class(r->tocList, "navigation-sidebar");
  g_signal_connect(r->tocList, "row-activated", G_CALLBACK(tocRowActivated), r.get());
  GtkWidget* scroller = gtk_scrolled_window_new();
  gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroller), r->tocList);
  gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroller), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
  GtkWidget* sideHeader = adw_header_bar_new();
  adw_header_bar_set_title_widget(ADW_HEADER_BAR(sideHeader), adw_window_title_new("Contents", ""));
  GtkWidget* side = adw_toolbar_view_new();
  adw_toolbar_view_add_top_bar(ADW_TOOLBAR_VIEW(side), sideHeader);
  adw_toolbar_view_set_content(ADW_TOOLBAR_VIEW(side), scroller);

  r->split = adw_overlay_split_view_new();
  adw_overlay_split_view_set_collapsed(ADW_OVERLAY_SPLIT_VIEW(r->split), TRUE);
  adw_overlay_split_view_set_sidebar(ADW_OVERLAY_SPLIT_VIEW(r->split), side);
  adw_overlay_split_view_set_content(ADW_OVERLAY_SPLIT_VIEW(r->split), content);
  adw_overlay_split_view_set_max_sidebar_width(ADW_OVERLAY_SPLIT_VIEW(r->split), 360);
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
  GtkEventController* scroll = gtk_event_controller_scroll_new(GTK_EVENT_CONTROLLER_SCROLL_BOTH_AXES);
  g_signal_connect(scroll, "scroll", G_CALLBACK(scrollCb), r.get());
  g_signal_connect(scroll, "scroll-end", G_CALLBACK(scrollEndCb), r.get());
  gtk_widget_add_controller(r->area, scroll);
  GtkGesture* swipe = gtk_gesture_swipe_new();
  gtk_gesture_single_set_touch_only(GTK_GESTURE_SINGLE(swipe), TRUE);
  g_signal_connect(swipe, "swipe", G_CALLBACK(swipeCb), r.get());
  gtk_widget_add_controller(r->area, GTK_EVENT_CONTROLLER(swipe));

  // The window owns a reference to the reader; a running layout job holds another.
  g_object_set_data_full(G_OBJECT(r->window), "reader", new std::shared_ptr<Reader>(r),
                         [](gpointer p) { delete static_cast<std::shared_ptr<Reader>*>(p); });
  g_signal_connect(r->window, "destroy", G_CALLBACK(windowDestroyed), r.get());

  g_windows[r->key] = r->window;
  gtk_window_present(GTK_WINDOW(r->window));
  gtk_widget_grab_focus(r->area);
  return r->window;
}
