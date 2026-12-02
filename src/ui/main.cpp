// SPDX-License-Identifier: GPL-3.0-or-later
#include <adwaita.h>

#include <memory>
#include <string>
#include <vector>

#include "library.h"
#include "prefs.h"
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

// Colour scheme must be set once libadwaita is initialised, before any window shows.
void on_startup(GApplication*, gpointer) { prefs_apply_scheme(); }

void on_activate(GApplication* gapp, gpointer) {
  if (g_store) library_window_show(GTK_APPLICATION(gapp), g_store.get());
  else open_placeholder(GTK_APPLICATION(gapp));
}

// Unique app: a second launch reaches this process and opens another window, sharing GTK state.
// "pagewren --add book.epub" (what the desktop entry's Exec line uses, so a file manager's "Open
// With" goes through it) adds the books to the library and reads the library copy.
// "pagewren book.epub" reads the file in place and leaves the library alone.
int on_command_line(GApplication* gapp, GApplicationCommandLine* cl, gpointer) {
  GVariantDict* opts = g_application_command_line_get_options_dict(cl);
  bool add = g_variant_dict_contains(opts, "add");
  int argc = 0;
  char** argv = g_application_command_line_get_arguments(cl, &argc);
  std::vector<std::string> paths;
  for (int i = 1; i < argc; ++i) {
    GFile* f = g_application_command_line_create_file_for_arg(cl, argv[i]);
    char* p = g_file_get_path(f);
    if (p) paths.push_back(p);
    g_free(p);
    g_object_unref(f);
  }
  g_strfreev(argv);
  if (paths.empty()) {
    g_application_activate(gapp);
  } else if (add && g_store) {
    library_add_and_open(GTK_APPLICATION(gapp), g_store.get(), paths);
  } else {
    for (auto& p : paths) reader_window_open(GTK_APPLICATION(gapp), p, g_store.get());
  }
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  g_store = er::Store::open(er::Store::defaultPath());
  if (!g_store) g_printerr("pagewren: could not open the database; reading position will not be saved\n");
  prefs_load(g_store.get());
  AdwApplication* gapp = adw_application_new("io.github.wyn-cmd.Pagewren", G_APPLICATION_HANDLES_COMMAND_LINE);
  g_application_add_main_option(G_APPLICATION(gapp), "add", 0, G_OPTION_FLAG_NONE, G_OPTION_ARG_NONE,
                                "Add the books to the library, then open them", nullptr);
  g_signal_connect(gapp, "startup", G_CALLBACK(on_startup), nullptr);
  g_signal_connect(gapp, "activate", G_CALLBACK(on_activate), nullptr);
  g_signal_connect(gapp, "command-line", G_CALLBACK(on_command_line), nullptr);
  int rc = g_application_run(G_APPLICATION(gapp), argc, argv);
  g_object_unref(gapp);
  g_store.reset();
  return rc;
}
