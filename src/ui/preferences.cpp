// SPDX-License-Identifier: GPL-3.0-or-later
// Preferences dialog (one per process).
#include <adwaita.h>

#include <vector>

#include "prefs.h"
#include "store.h"
#include "updater.h"
#include "version.h"

namespace {

AdwDialog* g_dialog = nullptr;
GtkWidget* g_checkRow = nullptr;  // the "Check now" row while the dialog is open
er::Store* g_store = nullptr;

GtkWidget* comboRow(const char* title, const char* subtitle, const char* const* items, int selected,
                    void (*onChange)(int)) {
  GtkWidget* row = adw_combo_row_new();
  adw_preferences_row_set_title(ADW_PREFERENCES_ROW(row), title);
  if (subtitle) adw_action_row_set_subtitle(ADW_ACTION_ROW(row), subtitle);
  GtkStringList* list = gtk_string_list_new(items);
  adw_combo_row_set_model(ADW_COMBO_ROW(row), G_LIST_MODEL(list));
  g_object_unref(list);
  adw_combo_row_set_selected(ADW_COMBO_ROW(row), static_cast<guint>(selected));
  g_signal_connect(row, "notify::selected", G_CALLBACK(+[](GObject* o, GParamSpec*, gpointer fn) {
    reinterpret_cast<void (*)(int)>(fn)(static_cast<int>(adw_combo_row_get_selected(ADW_COMBO_ROW(o))));
  }), reinterpret_cast<gpointer>(onChange));
  return row;
}

GtkWidget* spinRow(const char* title, const char* subtitle, double lo, double hi, double step, double value,
                   void (*onChange)(int)) {
  GtkWidget* row = adw_spin_row_new_with_range(lo, hi, step);
  adw_preferences_row_set_title(ADW_PREFERENCES_ROW(row), title);
  if (subtitle) adw_action_row_set_subtitle(ADW_ACTION_ROW(row), subtitle);
  adw_spin_row_set_value(ADW_SPIN_ROW(row), value);
  g_signal_connect(row, "notify::value", G_CALLBACK(+[](GObject* o, GParamSpec*, gpointer fn) {
    reinterpret_cast<void (*)(int)>(fn)(static_cast<int>(adw_spin_row_get_value(ADW_SPIN_ROW(o)) + 0.5));
  }), reinterpret_cast<gpointer>(onChange));
  return row;
}

}  // namespace

void preferences_show(GtkWidget* parent, er::Store* store) {
  if (g_dialog) {
    adw_dialog_present(g_dialog, parent);
    return;
  }
  g_store = store;
  Prefs& p = prefs();

  GtkWidget* appearance = adw_preferences_group_new();
  adw_preferences_group_set_title(ADW_PREFERENCES_GROUP(appearance), "Appearance");
  static const char* const themes[] = {"Follow system", "Light", "Dark", "Sepia", nullptr};
  adw_preferences_group_add(ADW_PREFERENCES_GROUP(appearance),
      comboRow("Theme", "Sets the app style and the default page colours. A book can have its own theme from the reader header. Sepia uses the light style.", themes, p.theme, [](int v) {
        prefs().theme = v;
        prefs_changed(g_store);
      }));
  static const char* const turns[] = {"Slide", "Flip", "None", nullptr};
  adw_preferences_group_add(ADW_PREFERENCES_GROUP(appearance),
      comboRow("Page turn", [] {
        gboolean on = TRUE;
        g_object_get(gtk_settings_get_default(), "gtk-enable-animations", &on, nullptr);
        return on ? "Always off while your desktop has animations turned off."
                  : "Your desktop has animations turned off, so pages turn instantly.";
      }(), turns, p.turnStyle, [](int v) {
        prefs().turnStyle = v;
        prefs_changed(g_store);
      }));

  static const char* const layouts[] = {"Automatic", "One page", "Two pages", nullptr};
  adw_preferences_group_add(ADW_PREFERENCES_GROUP(appearance),
      comboRow("Pages", "Two facing pages like an open book. The first page sits on the right, as in a printed book. Automatic uses two in a wide window; \"Two pages\" does so in any window wide enough to fit them.",
               layouts, p.pageLayout, [](int v) {
        prefs().pageLayout = v;
        prefs_changed(g_store);
      }));

  GtkWidget* text = adw_preferences_group_new();
  adw_preferences_group_set_title(ADW_PREFERENCES_GROUP(text), "Text");
  adw_preferences_group_set_description(ADW_PREFERENCES_GROUP(text),
                                        "Changing these re-flows the book. Text size is Ctrl+plus and Ctrl+minus.");
  std::vector<const char*> fonts;
  for (int i = 0; i < prefs_font_count(); ++i) fonts.push_back(prefs_font_label(i));
  fonts.push_back(nullptr);
  adw_preferences_group_add(ADW_PREFERENCES_GROUP(text), comboRow("Font", "Liberation Serif keeps each book's own fonts; the others replace them",  fonts.data(), p.fontChoice, [](int v) {
    prefs().fontChoice = v;
    prefs_changed(g_store);
  }));
  adw_preferences_group_add(ADW_PREFERENCES_GROUP(text), spinRow("Line spacing", "Percent of the normal spacing", 100, 200, 10, p.lineSpacing, [](int v) {
    prefs().lineSpacing = v;
    prefs_changed(g_store);
  }));
  adw_preferences_group_add(ADW_PREFERENCES_GROUP(text), spinRow("Margins", "Pixels around the text", 16, 120, 8, p.margin, [](int v) {
    prefs().margin = v;
    prefs_changed(g_store);
  }));
  GtkWidget* just = adw_switch_row_new();
  adw_preferences_row_set_title(ADW_PREFERENCES_ROW(just), "Justify text");
  adw_action_row_set_subtitle(ADW_ACTION_ROW(just), "Off keeps each book's own alignment");
  adw_switch_row_set_active(ADW_SWITCH_ROW(just), p.justify);
  g_signal_connect(just, "notify::active", G_CALLBACK(+[](GObject* o, GParamSpec*, gpointer) {
    prefs().justify = adw_switch_row_get_active(ADW_SWITCH_ROW(o));
    prefs_changed(g_store);
  }), nullptr);
  adw_preferences_group_add(ADW_PREFERENCES_GROUP(text), just);
  GtkWidget* hyph = adw_switch_row_new();
  adw_preferences_row_set_title(ADW_PREFERENCES_ROW(hyph), "Hyphenate text");
  adw_action_row_set_subtitle(ADW_ACTION_ROW(hyph), "Break long words at line ends, using the book's language. Off keeps words whole");
  adw_switch_row_set_active(ADW_SWITCH_ROW(hyph), p.hyphenate);
  g_signal_connect(hyph, "notify::active", G_CALLBACK(+[](GObject* o, GParamSpec*, gpointer) {
    prefs().hyphenate = adw_switch_row_get_active(ADW_SWITCH_ROW(o));
    prefs_changed(g_store);
  }), nullptr);
  adw_preferences_group_add(ADW_PREFERENCES_GROUP(text), hyph);

  GtkWidget* updates = adw_preferences_group_new();
  adw_preferences_group_set_title(ADW_PREFERENCES_GROUP(updates), "Updates");
  GtkWidget* auto_ = adw_switch_row_new();
  adw_preferences_row_set_title(ADW_PREFERENCES_ROW(auto_), "Check for updates");
  adw_action_row_set_subtitle(ADW_ACTION_ROW(auto_),
                              "About once a day, Pagewren asks GitHub for the latest release and offers it in the library window. Nothing is installed until you click Update.");
  adw_switch_row_set_active(ADW_SWITCH_ROW(auto_), p.updateCheck);
  g_signal_connect(auto_, "notify::active", G_CALLBACK(+[](GObject* o, GParamSpec*, gpointer) {
    prefs().updateCheck = adw_switch_row_get_active(ADW_SWITCH_ROW(o));
    prefs_changed(g_store);
  }), nullptr);
  adw_preferences_group_add(ADW_PREFERENCES_GROUP(updates), auto_);
  GtkWidget* now = adw_action_row_new();
  adw_preferences_row_set_title(ADW_PREFERENCES_ROW(now), "Check now");
  adw_action_row_set_subtitle(ADW_ACTION_ROW(now), (std::string("This is Pagewren ") + er::version()).c_str());
  GtkWidget* nowButton = gtk_button_new_with_label("Check");
  gtk_widget_set_valign(nowButton, GTK_ALIGN_CENTER);
  adw_action_row_add_suffix(ADW_ACTION_ROW(now), nowButton);
  g_checkRow = now;
  g_signal_connect(nowButton, "clicked", G_CALLBACK(+[](GtkButton*, gpointer) {
    if (g_checkRow) adw_action_row_set_subtitle(ADW_ACTION_ROW(g_checkRow), "Checking…");
    updater_check_now(g_store, [](const char* status, void*) {
      if (g_checkRow) adw_action_row_set_subtitle(ADW_ACTION_ROW(g_checkRow), status);  // null once the dialog has closed
    }, nullptr);
  }), nullptr);
  adw_preferences_group_add(ADW_PREFERENCES_GROUP(updates), now);

  GtkWidget* page = adw_preferences_page_new();
  adw_preferences_page_add(ADW_PREFERENCES_PAGE(page), ADW_PREFERENCES_GROUP(appearance));
  adw_preferences_page_add(ADW_PREFERENCES_PAGE(page), ADW_PREFERENCES_GROUP(text));
  adw_preferences_page_add(ADW_PREFERENCES_PAGE(page), ADW_PREFERENCES_GROUP(updates));
  g_dialog = adw_preferences_dialog_new();
  adw_dialog_set_title(g_dialog, "Preferences");
  adw_preferences_dialog_add(ADW_PREFERENCES_DIALOG(g_dialog), ADW_PREFERENCES_PAGE(page));
  g_signal_connect(g_dialog, "closed", G_CALLBACK(+[](AdwDialog*, gpointer) { g_dialog = nullptr; g_checkRow = nullptr; }), nullptr);
  adw_dialog_present(g_dialog, parent);
}
