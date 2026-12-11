// SPDX-License-Identifier: GPL-3.0-or-later
// Reading statistics dialog (one per process): totals for a period, a daily chart, a weekday-by-hour grid
// and the books read in the period with their pace. Everything comes from the local store.
#include "statistics.h"

#include <adwaita.h>
#include <pango/pangocairo.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <iterator>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "prefs.h"
#include "store.h"

namespace {

constexpr int64_t kDay = 86400;
constexpr int kChartDaysAllTime = 365;

struct Period { const char* label; int days; };  // days 0: all time
constexpr Period kPeriods[] = {{"Last 7 days", 7}, {"Last 30 days", 30}, {"Last year", 365}, {"All time", 0}};
constexpr int kPeriodCount = sizeof(kPeriods) / sizeof(kPeriods[0]);
const char* const kWeekdays[7] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};

struct Dialog {
  er::Store* store = nullptr;
  AdwDialog* dialog = nullptr;
  GtkWidget *period = nullptr;
  GtkWidget *timeValue = nullptr, *pagesValue = nullptr, *paceValue = nullptr, *sessionsValue = nullptr,
            *sessionsExtra = nullptr, *finishedValue = nullptr, *streakValue = nullptr;
  GtkWidget *chart = nullptr, *chartCaption = nullptr, *heat = nullptr, *books = nullptr;
  std::vector<int64_t> chartSeconds;  // one per day, oldest first
  int64_t heatMax = 1;
  int64_t heatSecs[7][24] = {};  // seconds by weekday (0 is Sunday) and hour
};

Dialog* g_dialog = nullptr;

// The accent colour as 0..1 components.
void accentRgb(double& r, double& g, double& b) {
  uint32_t c = prefs_accent_color();
  r = ((c >> 16) & 0xFF) / 255.0;
  g = ((c >> 8) & 0xFF) / 255.0;
  b = (c & 0xFF) / 255.0;
}

std::string fmtDuration(int64_t s) {
  if (s <= 0) return "0 min";
  if (s < 60) return "< 1 min";
  int64_t m = s / 60;
  if (m < 60) return std::to_string(m) + " min";
  return std::to_string(m / 60) + " h " + std::to_string(m % 60) + " min";
}

// Pages per hour of reading time; a dash until there is a minute of reading to divide by.
std::string fmtPace(int64_t pages, int64_t seconds) {
  if (seconds < 60) return "–";
  return std::to_string(std::llround(pages * 3600.0 / seconds)) + " pages/h";
}

std::string fmtDate(int64_t when) {
  std::time_t tt = static_cast<std::time_t>(when);
  std::tm tmv{};
  localtime_r(&tt, &tmv);
  char buf[32];
  std::strftime(buf, sizeof buf, "%d %b %Y", &tmv);
  return buf;
}

// Days in a row with reading, ending today, or yesterday while today has none yet.
int streakDays(er::Store* store, int64_t now) {
  std::set<std::string> have;
  for (auto& d : store->readingDays(0, now))
    if (d.seconds > 0 || d.pages > 0) have.insert(d.day);
  int back = have.count(er::localDayString(now)) ? 0 : 1;
  int n = 0;
  while (have.count(er::localDayString(now - (back + n) * kDay))) ++n;
  return n;
}

// Draws one line of text in the current cairo colour.
void showText(cairo_t* cr, GtkWidget* w, const std::string& text, double x, double y) {
  PangoLayout* lay = gtk_widget_create_pango_layout(w, text.c_str());
  cairo_move_to(cr, x, y);
  pango_cairo_show_layout(cr, lay);
  g_object_unref(lay);
}

void drawChart(GtkDrawingArea* area, cairo_t* cr, int w, int h, gpointer data) {
  auto* d = static_cast<Dialog*>(data);
  const auto& v = d->chartSeconds;
  if (v.empty() || w <= 0 || h <= 0) return;
  int64_t mx = 1;
  for (int64_t s : v) mx = std::max(mx, s);
  double ar, ag, ab;
  accentRgb(ar, ag, ab);
  const double bottom = h - 4, top = 4;
  const double slot = static_cast<double>(w) / v.size();
  const double bw = std::max(1.0, slot * 0.7);
  cairo_set_source_rgba(cr, ar, ag, ab, 1);
  for (size_t i = 0; i < v.size(); ++i) {
    if (v[i] <= 0) continue;
    double bh = std::max(2.0, static_cast<double>(v[i]) / mx * (bottom - top));
    cairo_rectangle(cr, i * slot + (slot - bw) / 2, bottom - bh, bw, bh);
  }
  cairo_fill(cr);
  cairo_set_source_rgba(cr, 0.5, 0.5, 0.5, 0.6);
  cairo_rectangle(cr, 0, bottom, w, 1);
  cairo_fill(cr);
  (void)area;
}

void drawHeat(GtkDrawingArea* area, cairo_t* cr, int w, int h, gpointer data) {
  auto* d = static_cast<Dialog*>(data);
  if (w <= 0 || h <= 0) return;
  const double labelW = 40, labelH = 18;
  const double cw = (w - labelW) / 24.0, ch = (h - labelH) / 7.0;
  double ar, ag, ab;
  accentRgb(ar, ag, ab);
  cairo_set_source_rgba(cr, 0.5, 0.5, 0.5, 1);
  for (int hour = 0; hour < 24; hour += 3) showText(cr, GTK_WIDGET(area), std::to_string(hour), labelW + hour * cw, 0);
  for (int row = 0; row < 7; ++row) {
    int wd = (row + 1) % 7;  // Monday first
    cairo_set_source_rgba(cr, 0.5, 0.5, 0.5, 1);
    showText(cr, GTK_WIDGET(area), kWeekdays[wd], 0, labelH + row * ch + 2);
    for (int hour = 0; hour < 24; ++hour) {
      int64_t v = d->heatSecs[wd][hour];
      if (v > 0) cairo_set_source_rgba(cr, ar, ag, ab, 0.15 + 0.85 * static_cast<double>(v) / d->heatMax);
      else cairo_set_source_rgba(cr, 0.5, 0.5, 0.5, 0.15);
      cairo_rectangle(cr, labelW + hour * cw + 1, labelH + row * ch + 1, cw - 2, ch - 2);
      cairo_fill(cr);
    }
  }
}

void refresh(Dialog* d) {
  const int64_t now = std::time(nullptr);
  const int idx = std::clamp(static_cast<int>(gtk_drop_down_get_selected(GTK_DROP_DOWN(d->period))), 0, kPeriodCount - 1);
  const int days = kPeriods[idx].days;
  const int64_t from = days > 0 ? now - (days - 1) * kDay : 0;

  int64_t secs = 0, pages = 0;
  for (const auto& day : d->store->readingDays(from, now)) {
    secs += day.seconds;
    pages += day.pages;
  }
  const auto sess = d->store->sessionSummary(from, now);
  gtk_label_set_text(GTK_LABEL(d->timeValue), fmtDuration(secs).c_str());
  gtk_label_set_text(GTK_LABEL(d->pagesValue), std::to_string(pages).c_str());
  gtk_label_set_text(GTK_LABEL(d->paceValue), fmtPace(pages, secs).c_str());
  gtk_label_set_text(GTK_LABEL(d->sessionsValue), std::to_string(sess.count).c_str());
  gtk_label_set_text(GTK_LABEL(d->sessionsExtra),
                     sess.count > 0 ? ("average " + fmtDuration(sess.seconds / sess.count) + ", " +
                                       std::to_string(sess.pages / sess.count) + " pages")
                                          .c_str()
                                    : "no sessions in this period");
  gtk_label_set_text(GTK_LABEL(d->finishedValue), std::to_string(d->store->finishedCount(from, now)).c_str());
  const int streak = streakDays(d->store, now);
  gtk_label_set_text(GTK_LABEL(d->streakValue), (std::to_string(streak) + (streak == 1 ? " day" : " days")).c_str());

  // Daily chart: the period, or the last year for all time. Days without reading are zero.
  const int n = days > 0 ? days : kChartDaysAllTime;
  std::map<std::string, int64_t> byDay;
  for (const auto& day : d->store->readingDays(now - (n - 1) * kDay, now)) byDay[day.day] = day.seconds;
  d->chartSeconds.assign(n, 0);
  for (int i = 0; i < n; ++i) d->chartSeconds[i] = byDay[er::localDayString(now - (n - 1 - i) * kDay)];
  gtk_label_set_text(GTK_LABEL(d->chartCaption),
                     ("Reading time per day, the last " + std::to_string(n) + " days").c_str());
  gtk_widget_queue_draw(d->chart);

  // Weekday by hour.
  for (auto& row : d->heatSecs) std::fill(std::begin(row), std::end(row), int64_t{0});
  d->heatMax = 1;
  for (const auto& h : d->store->readingByHour(from, now)) {
    if (h.weekday < 0 || h.weekday > 6 || h.hour < 0 || h.hour > 23) continue;
    d->heatSecs[h.weekday][h.hour] = h.seconds;
    d->heatMax = std::max(d->heatMax, h.seconds);
  }
  gtk_widget_queue_draw(d->heat);

  // Books read in the period, with pace. The time-left estimate uses all reading of the book.
  while (GtkWidget* old = gtk_widget_get_first_child(d->books)) gtk_box_remove(GTK_BOX(d->books), old);
  std::map<std::string, er::LibraryEntry> entries;
  for (auto& e : d->store->libraryEntries()) entries[e.path] = e;
  std::map<std::string, er::Store::BookReading> lifetime;
  for (auto& b : d->store->bookReadings(0, now)) lifetime[b.bookPath] = b;

  GtkWidget* list = gtk_list_box_new();
  gtk_list_box_set_selection_mode(GTK_LIST_BOX(list), GTK_SELECTION_NONE);
  gtk_widget_add_css_class(list, "boxed-list");
  const auto listed = d->store->bookReadings(from, now);
  if (listed.empty()) {
    GtkWidget* row = adw_action_row_new();
    adw_preferences_row_set_title(ADW_PREFERENCES_ROW(row), "No reading in this period");
    gtk_list_box_append(GTK_LIST_BOX(list), row);
  }
  for (const auto& b : listed) {
    auto e = entries.find(b.bookPath);
    std::string title = e != entries.end() ? e->second.title
                                           : std::filesystem::path(b.bookPath).filename().string();
    std::vector<std::string> parts;
    parts.push_back(fmtDuration(b.seconds));
    parts.push_back(std::to_string(b.pages) + (b.pages == 1 ? " page" : " pages"));
    if (b.seconds >= 60) parts.push_back(fmtPace(b.pages, b.seconds));
    parts.push_back(std::to_string(b.sessions) + (b.sessions == 1 ? " session" : " sessions"));
    auto life = lifetime.find(b.bookPath);
    if (life != lifetime.end() && life->second.finished) {
      parts.push_back("finished " + fmtDate(*life->second.finished));
    } else if (e != entries.end() && life != lifetime.end() && life->second.seconds > 0) {
      const double p = e->second.progress;
      if (p >= 0.02 && p < 0.995) {
        const int64_t left = static_cast<int64_t>(life->second.seconds * (1 - p) / p);
        parts.push_back("about " + fmtDuration(left) + " left at this pace");
      }
    }
    std::string subtitle;
    for (size_t i = 0; i < parts.size(); ++i) subtitle += (i ? " · " : "") + parts[i];
    GtkWidget* row = adw_action_row_new();
    char* esc = g_markup_escape_text(title.c_str(), -1);
    adw_preferences_row_set_title(ADW_PREFERENCES_ROW(row), esc);
    g_free(esc);
    esc = g_markup_escape_text(subtitle.c_str(), -1);
    adw_action_row_set_subtitle(ADW_ACTION_ROW(row), esc);
    g_free(esc);
    gtk_list_box_append(GTK_LIST_BOX(list), row);
  }
  gtk_box_append(GTK_BOX(d->books), list);
}

GtkWidget* sectionTitle(const char* text) {
  GtkWidget* l = gtk_label_new(text);
  gtk_widget_add_css_class(l, "heading");
  gtk_widget_set_halign(l, GTK_ALIGN_START);
  return l;
}

GtkWidget* caption(const char* text) {
  GtkWidget* l = gtk_label_new(text);
  gtk_widget_add_css_class(l, "dim-label");
  gtk_label_set_wrap(GTK_LABEL(l), TRUE);
  gtk_widget_set_halign(l, GTK_ALIGN_START);
  gtk_label_set_xalign(GTK_LABEL(l), 0);
  return l;
}

// A summary figure: a large value over its caption. The value label is returned through out.
GtkWidget* statBlock(const char* name, GtkWidget** out) {
  GtkWidget* box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
  GtkWidget* value = gtk_label_new("–");
  gtk_widget_add_css_class(value, "title-2");
  gtk_widget_set_halign(value, GTK_ALIGN_START);
  *out = value;
  gtk_box_append(GTK_BOX(box), value);
  gtk_box_append(GTK_BOX(box), caption(name));
  return box;
}

Dialog* build() {
  auto* d = new Dialog();
  d->dialog = adw_dialog_new();
  adw_dialog_set_title(d->dialog, "Reading statistics");
  adw_dialog_set_content_width(d->dialog, 640);
  adw_dialog_set_content_height(d->dialog, 720);

  GtkWidget* body = gtk_box_new(GTK_ORIENTATION_VERTICAL, 24);
  gtk_widget_set_margin_top(body, 16);
  gtk_widget_set_margin_bottom(body, 24);
  gtk_widget_set_margin_start(body, 24);
  gtk_widget_set_margin_end(body, 24);

  const char* labels[kPeriodCount + 1];
  for (int i = 0; i < kPeriodCount; ++i) labels[i] = kPeriods[i].label;
  labels[kPeriodCount] = nullptr;
  d->period = gtk_drop_down_new_from_strings(labels);
  gtk_drop_down_set_selected(GTK_DROP_DOWN(d->period), 1);  // last 30 days
  gtk_widget_set_halign(d->period, GTK_ALIGN_START);
  g_signal_connect(d->period, "notify::selected", G_CALLBACK(+[](GObject*, GParamSpec*, gpointer p) {
    refresh(static_cast<Dialog*>(p));
  }), d);
  gtk_box_append(GTK_BOX(body), d->period);

  GtkWidget* grid = gtk_grid_new();
  gtk_grid_set_column_homogeneous(GTK_GRID(grid), TRUE);
  gtk_grid_set_column_spacing(GTK_GRID(grid), 12);
  gtk_grid_set_row_spacing(GTK_GRID(grid), 16);
  gtk_grid_attach(GTK_GRID(grid), statBlock("Time read", &d->timeValue), 0, 0, 1, 1);
  gtk_grid_attach(GTK_GRID(grid), statBlock("Pages read", &d->pagesValue), 1, 0, 1, 1);
  gtk_grid_attach(GTK_GRID(grid), statBlock("Pages per hour", &d->paceValue), 2, 0, 1, 1);
  GtkWidget* sessions = statBlock("Sessions", &d->sessionsValue);
  d->sessionsExtra = caption("");
  gtk_box_append(GTK_BOX(sessions), d->sessionsExtra);
  gtk_grid_attach(GTK_GRID(grid), sessions, 0, 1, 1, 1);
  gtk_grid_attach(GTK_GRID(grid), statBlock("Books finished", &d->finishedValue), 1, 1, 1, 1);
  gtk_grid_attach(GTK_GRID(grid), statBlock("Current streak", &d->streakValue), 2, 1, 1, 1);
  gtk_box_append(GTK_BOX(body), grid);

  gtk_box_append(GTK_BOX(body), sectionTitle("Daily reading"));
  d->chartCaption = caption("");
  gtk_box_append(GTK_BOX(body), d->chartCaption);
  d->chart = gtk_drawing_area_new();
  gtk_widget_set_size_request(d->chart, -1, 140);
  gtk_drawing_area_set_draw_func(GTK_DRAWING_AREA(d->chart), drawChart, d, nullptr);
  gtk_box_append(GTK_BOX(body), d->chart);

  gtk_box_append(GTK_BOX(body), sectionTitle("When you read"));
  gtk_box_append(GTK_BOX(body), caption("Local time, by weekday and hour. Darker cells have more reading time."));
  d->heat = gtk_drawing_area_new();
  gtk_widget_set_size_request(d->heat, -1, 200);
  gtk_drawing_area_set_draw_func(GTK_DRAWING_AREA(d->heat), drawHeat, d, nullptr);
  gtk_box_append(GTK_BOX(body), d->heat);

  gtk_box_append(GTK_BOX(body), sectionTitle("Books"));
  gtk_box_append(GTK_BOX(body), caption("Time left is an estimate from the reading time on this book so far."));
  d->books = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
  gtk_box_append(GTK_BOX(body), d->books);

  GtkWidget* scroll = gtk_scrolled_window_new();
  gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), body);
  GtkWidget* view = adw_toolbar_view_new();
  adw_toolbar_view_add_top_bar(ADW_TOOLBAR_VIEW(view), adw_header_bar_new());
  adw_toolbar_view_set_content(ADW_TOOLBAR_VIEW(view), scroll);
  adw_dialog_set_child(d->dialog, view);
  g_signal_connect(d->dialog, "closed", G_CALLBACK(+[](AdwDialog*, gpointer data) {
    auto* dlg = static_cast<Dialog*>(data);
    if (g_dialog == dlg) g_dialog = nullptr;
    delete dlg;
  }), d);
  return d;
}

}  // namespace

void statistics_show(GtkWidget* parent, er::Store* store) {
  if (!g_dialog) g_dialog = build();
  g_dialog->store = store;
  refresh(g_dialog);
  adw_dialog_present(g_dialog->dialog, parent);
}
