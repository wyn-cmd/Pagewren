// SPDX-License-Identifier: GPL-3.0-or-later
#include "prefs.h"

#include <algorithm>
#include <cstdio>

#include "reader.h"
#include "store.h"

namespace {

struct Font {
  const char* label;
  const char* family;
};
constexpr Font kFonts[] = {
    {"Liberation Serif", "Liberation Serif"},
    {"Serif (system)", "serif"},
    {"Sans-serif (system)", "sans-serif"},
    {"Monospace (system)", "monospace"},
};
constexpr int kFontCount = sizeof(kFonts) / sizeof(kFonts[0]);

Prefs g_prefs;

int get(er::Store* s, const char* key, int fallback, int lo, int hi) {
  auto v = s->intSetting(key);
  return v ? std::clamp(*v, lo, hi) : fallback;
}

}  // namespace

Prefs& prefs() { return g_prefs; }

int prefs_font_count() { return kFontCount; }
const char* prefs_font_label(int c) { return kFonts[std::clamp(c, 0, kFontCount - 1)].label; }
const char* prefs_font_family(int c) { return kFonts[std::clamp(c, 0, kFontCount - 1)].family; }

void prefs_load(er::Store* s) {
  if (!s) return;
  Prefs p;
  p.turnStyle = get(s, "turn_style", p.turnStyle, 0, 2);
  p.theme = get(s, "theme", p.theme, 0, 3);
  p.fontChoice = get(s, "font_choice", p.fontChoice, 0, kFontCount - 1);
  p.lineSpacing = get(s, "line_pct", p.lineSpacing, 100, 200);
  p.margin = get(s, "margin_px", p.margin, 16, 120);
  p.justify = get(s, "justify", p.justify, 0, 1) != 0;
  p.hyphenate = get(s, "hyphenate", p.hyphenate, 0, 1) != 0;
  p.pageLayout = get(s, "page_layout", p.pageLayout, 0, 2);
  p.updateCheck = get(s, "update_check", p.updateCheck, 0, 1) != 0;
  g_prefs = p;
}

void prefs_save(er::Store* s) {
  if (!s) return;
  const Prefs& p = g_prefs;
  s->setIntSetting("turn_style", p.turnStyle);
  s->setIntSetting("theme", p.theme);
  s->setIntSetting("font_choice", p.fontChoice);
  s->setIntSetting("line_pct", p.lineSpacing);
  s->setIntSetting("margin_px", p.margin);
  s->setIntSetting("justify", p.justify ? 1 : 0);
  s->setIntSetting("hyphenate", p.hyphenate ? 1 : 0);
  s->setIntSetting("page_layout", p.pageLayout);
  s->setIntSetting("update_check", p.updateCheck ? 1 : 0);
}

ThemeColors prefs_theme_colors_for(int theme) {
  int t = theme;
  if (t == THEME_SYSTEM) t = adw_style_manager_get_dark(adw_style_manager_get_default()) ? THEME_DARK : THEME_LIGHT;
  switch (t) {
    case THEME_DARK: return {0xD6D6D6, 0x242424};  // libadwaita's dark window_bg_color, the library's background
    case THEME_SEPIA: return {0x4B3A2A, 0xF3E9D2};
    default: return {0x1C1C1C, 0xFFFFFF};
  }
}

ThemeColors prefs_theme_colors() { return prefs_theme_colors_for(g_prefs.theme); }

bool prefs_animations_on() {
  if (g_prefs.turnStyle == ER_TURN_NONE) return false;
  gboolean on = TRUE;
  g_object_get(gtk_settings_get_default(), "gtk-enable-animations", &on, nullptr);
  return on;
}

uint32_t prefs_accent_color() {
  return adw_style_manager_get_dark(adw_style_manager_get_default()) ? 0xE9663F : 0xD9532F;
}

namespace {

// The accent (selection, active controls, focus rings, suggested-action buttons) as coral orange, replacing
// libadwaita's blue, with white text on it. A little lighter in the dark style.
void apply_accent() {
  static GtkCssProvider* provider = nullptr;
  if (!provider) {
    provider = gtk_css_provider_new();
    gtk_style_context_add_provider_for_display(gdk_display_get_default(), GTK_STYLE_PROVIDER(provider),
                                               GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
  }
  char css[160];
  std::snprintf(css, sizeof css,
                "@define-color accent_bg_color #%06X;\n@define-color accent_color #%06X;\n@define-color accent_fg_color #FFFFFF;\n",
                prefs_accent_color(), prefs_accent_color());
  gtk_css_provider_load_from_string(provider, css);
}

}  // namespace

void prefs_apply_scheme() {
  AdwStyleManager* m = adw_style_manager_get_default();
  static bool following = false;
  if (!following) {
    following = true;
    // With "system" the page colours depend on the desktop style: re-flow when it changes.
    g_signal_connect(m, "notify::dark", G_CALLBACK(+[](GObject*, GParamSpec*, gpointer) {
      apply_accent();
      reader_prefs_changed();  // a book may follow the system style on its own
    }), nullptr);
  }
  AdwColorScheme scheme = ADW_COLOR_SCHEME_DEFAULT;
  if (g_prefs.theme == THEME_LIGHT || g_prefs.theme == THEME_SEPIA) scheme = ADW_COLOR_SCHEME_FORCE_LIGHT;
  else if (g_prefs.theme == THEME_DARK) scheme = ADW_COLOR_SCHEME_FORCE_DARK;
  adw_style_manager_set_color_scheme(m, scheme);
  apply_accent();
}

void prefs_changed(er::Store* store) {
  prefs_save(store);
  prefs_apply_scheme();
  reader_prefs_changed();
}
