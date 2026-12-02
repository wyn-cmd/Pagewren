// SPDX-License-Identifier: GPL-3.0-or-later
#include <adwaita.h>

#include <chrono>
#include <cstdio>
#include <memory>
#include <string>

#include "engine.h"

namespace {

using Clock = std::chrono::steady_clock;
double msSince(Clock::time_point t) {
  return std::chrono::duration<double, std::milli>(Clock::now() - t).count();
}

// One reader window: owns its engine and its rendered page. Freed when the window is destroyed.
struct App {
  er::Engine engine;
  er::PageImage page;
  std::string path;
  GtkWidget* area = nullptr;
  GtkWidget* window = nullptr;
  bool opened = false;
  int scale = 1;

  void rerender() {
    auto t = Clock::now();
    engine.render(page);
    std::fprintf(stderr, "render: %.1f ms (page %d/%d)\n", msSince(t), engine.currentPage() + 1, engine.pageCount());
    gtk_widget_queue_draw(area);
  }
};

void draw_cb(GtkDrawingArea*, cairo_t* cr, int, int, gpointer data) {
  App* app = static_cast<App*>(data);
  if (app->page.pixels.empty()) return;
  cairo_surface_t* s = cairo_image_surface_create_for_data(app->page.pixels.data(), CAIRO_FORMAT_RGB24, app->page.width,
                                                           app->page.height, app->page.stride);
  cairo_surface_set_device_scale(s, app->scale, app->scale);
  cairo_set_source_surface(cr, s, 0, 0);
  cairo_paint(cr);
  cairo_surface_destroy(s);
}

void resize_cb(GtkDrawingArea* area, int w, int h, gpointer data) {
  App* app = static_cast<App*>(data);
  app->scale = gtk_widget_get_scale_factor(GTK_WIDGET(area));
  int pw = w * app->scale, ph = h * app->scale;
  if (!app->opened) {
    er::EngineSettings s;
    s.fontSizePx = 22 * app->scale;
    s.marginPx = 48 * app->scale;
    auto t = Clock::now();
    if (!app->engine.open(app->path, pw, ph, s)) {
      std::fprintf(stderr, "failed to open %s\n", app->path.c_str());
      return;
    }
    std::fprintf(stderr, "open: %.1f ms\n", msSince(t));
    app->opened = true;
    gtk_window_set_title(GTK_WINDOW(app->window), app->engine.title().c_str());
  } else {
    app->engine.resize(pw, ph);
  }
  app->rerender();
}

gboolean key_cb(GtkEventControllerKey*, guint keyval, guint, GdkModifierType, gpointer data) {
  App* app = static_cast<App*>(data);
  bool moved = false;
  switch (keyval) {
    case GDK_KEY_Right: case GDK_KEY_space: case GDK_KEY_Page_Down: moved = app->engine.nextPage(); break;
    case GDK_KEY_Left: case GDK_KEY_Page_Up: moved = app->engine.prevPage(); break;
    default: return FALSE;
  }
  if (moved) app->rerender();
  return TRUE;
}

void destroy_cb(GtkWidget*, gpointer data) { delete static_cast<App*>(data); }

// Opens one window. An empty path shows a placeholder until the library view exists (milestone 3).
void open_window(GtkApplication* gapp, const std::string& path) {
  App* app = new App;
  app->path = path;
  app->window = adw_application_window_new(gapp);
  gtk_window_set_default_size(GTK_WINDOW(app->window), 900, 700);
  g_signal_connect(app->window, "destroy", G_CALLBACK(destroy_cb), app);
  if (path.empty()) {
    GtkWidget* page = adw_status_page_new();
    adw_status_page_set_title(ADW_STATUS_PAGE(page), "No book open");
    adw_status_page_set_description(ADW_STATUS_PAGE(page), "Run pagewren book.epub to open a book.");
    adw_application_window_set_content(ADW_APPLICATION_WINDOW(app->window), page);
  } else {
    app->area = gtk_drawing_area_new();
    gtk_widget_set_hexpand(app->area, TRUE);
    gtk_widget_set_vexpand(app->area, TRUE);
    gtk_drawing_area_set_draw_func(GTK_DRAWING_AREA(app->area), draw_cb, app, nullptr);
    g_signal_connect(app->area, "resize", G_CALLBACK(resize_cb), app);
    GtkEventController* keys = gtk_event_controller_key_new();
    g_signal_connect(keys, "key-pressed", G_CALLBACK(key_cb), app);
    gtk_widget_add_controller(app->window, keys);
    adw_application_window_set_content(ADW_APPLICATION_WINDOW(app->window), app->area);
  }
  gtk_window_present(GTK_WINDOW(app->window));
}

void on_activate(GApplication* gapp, gpointer) { open_window(GTK_APPLICATION(gapp), ""); }

// Unique app: a second launch reaches this process and opens another window, sharing GTK state.
void on_open(GApplication* gapp, GFile** files, int n, const char*, gpointer) {
  for (int i = 0; i < n; ++i) {
    char* p = g_file_get_path(files[i]);
    if (p) open_window(GTK_APPLICATION(gapp), p);
    g_free(p);
  }
}

}  // namespace

int main(int argc, char** argv) {
  // TODO(milestone 5): replace the placeholder application id with the real one.
  AdwApplication* gapp = adw_application_new("io.github.wyn-cmd.Pagewren", G_APPLICATION_HANDLES_OPEN);
  g_signal_connect(gapp, "activate", G_CALLBACK(on_activate), nullptr);
  g_signal_connect(gapp, "open", G_CALLBACK(on_open), nullptr);
  int rc = g_application_run(G_APPLICATION(gapp), argc, argv);
  g_object_unref(gapp);
  return rc;
}
