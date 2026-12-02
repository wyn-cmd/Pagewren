// SPDX-License-Identifier: GPL-3.0-or-later
#include <adwaita.h>

#include <memory>
#include <string>

#include "library.h"
#include "reader.h"
#include "store.h"

namespace {

// Process-wide: the application is unique, so every window shares one store.
std::unique_ptr<er::Store> g_store;

// Shown only when the database cannot be opened, so there is no library to show.
void open_placeholder(GtkApplication* gapp) {
  GtkWidget* window = adw_application_window_new(gapp);
  gtk_window_set_default_size(GTK_WINDOW(window), 900, 700);
  GtkWidget* page = adw_status_page_new();
  adw_status_page_set_title(ADW_STATUS_PAGE(page), "Library unavailable");
  adw_status_page_set_description(ADW_STATUS_PAGE(page),
                                  "Pagewren could not open its database. You can still run pagewren book.epub to read a file.");
  adw_application_window_set_content(ADW_APPLICATION_WINDOW(window), page);
  gtk_window_present(GTK_WINDOW(window));
}

void on_activate(GApplication* gapp, gpointer) {
  if (g_store) library_window_show(GTK_APPLICATION(gapp), g_store.get());
  else open_placeholder(GTK_APPLICATION(gapp));
}

// Unique app: a second launch reaches this process and opens another window, sharing GTK state.
void on_open(GApplication* gapp, GFile** files, int n, const char*, gpointer) {
  for (int i = 0; i < n; ++i) {
    char* p = g_file_get_path(files[i]);
    if (p) reader_window_open(GTK_APPLICATION(gapp), p, g_store.get());
    g_free(p);
  }
}

}  // namespace

int main(int argc, char** argv) {
  g_store = er::Store::open(er::Store::defaultPath());
  if (!g_store) g_printerr("pagewren: could not open the database; reading position will not be saved\n");
  AdwApplication* gapp = adw_application_new("io.github.wyn-cmd.Pagewren", G_APPLICATION_HANDLES_OPEN);
  g_signal_connect(gapp, "activate", G_CALLBACK(on_activate), nullptr);
  g_signal_connect(gapp, "open", G_CALLBACK(on_open), nullptr);
  int rc = g_application_run(G_APPLICATION(gapp), argc, argv);
  g_object_unref(gapp);
  g_store.reset();
  return rc;
}
