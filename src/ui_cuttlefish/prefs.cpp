// SPDX-License-Identifier: GPL-3.0-or-later
#include "prefs.h"

#include <algorithm>
#include <vector>

#include "store.h"
#include "ui/theme.h"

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
std::vector<std::function<void()>> g_listeners;
bool g_watchingTheme = false;

int getInt(er::Store* s, const char* key, int fallback, int lo, int hi) {
  auto v = s->intSetting(key);
  return v ? std::clamp(*v, lo, hi) : fallback;
}

void notifyListeners() {
  for (auto& fn : g_listeners) {
    if (fn) fn();
  }
}

}  // namespace

Prefs& prefs() { return g_prefs; }

int prefs_font_count() { return kFontCount; }
const char* prefs_font_label(int c) { return kFonts[std::clamp(c, 0, kFontCount - 1)].label; }
const char* prefs_font_family(int c) { return kFonts[std::clamp(c, 0, kFontCount - 1)].family; }

void prefs_load(er::Store* s) {
  if (!s) return;
  Prefs p;
  p.turnStyle = getInt(s, "turn_style", p.turnStyle, 0, 2);
  p.theme = getInt(s, "theme", p.theme, 0, 3);
  p.fontChoice = getInt(s, "font_choice", p.fontChoice, 0, kFontCount - 1);
  p.lineSpacing = getInt(s, "line_pct", p.lineSpacing, 100, 200);
  p.margin = getInt(s, "margin_px", p.margin, 16, 120);
  p.justify = getInt(s, "justify", p.justify, 0, 1) != 0;
  p.hyphenate = getInt(s, "hyphenate", p.hyphenate, 0, 1) != 0;
  p.pageLayout = getInt(s, "page_layout", p.pageLayout, 0, 2);
  p.updateCheck = getInt(s, "update_check", p.updateCheck, 0, 1) != 0;
  p.adaptiveComicBg = getInt(s, "adaptive_comic_bg", p.adaptiveComicBg, 0, 1) != 0;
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
  s->setIntSetting("adaptive_comic_bg", p.adaptiveComicBg ? 1 : 0);
}

bool prefs_is_dark() {
  if (g_prefs.theme == THEME_DARK) return true;
  if (g_prefs.theme == THEME_LIGHT || g_prefs.theme == THEME_SEPIA) return false;
  return cutefish::ui::Theme::current().darkMode;
}

ThemeColors prefs_theme_colors_for(int theme) {
  int t = theme;
  if (t == THEME_SYSTEM) t = cutefish::ui::Theme::current().darkMode ? THEME_DARK : THEME_LIGHT;
  switch (t) {
    case THEME_DARK: return {0xD6D6D6, 0x242424};
    case THEME_SEPIA: return {0x4B3A2A, 0xF3E9D2};
    default: return {0x1C1C1C, 0xFFFFFF};
  }
}

bool prefs_animations_on() {
  return g_prefs.turnStyle != ER_TURN_NONE;
}

uint32_t prefs_accent_color() {
  return prefs_is_dark() ? 0xE9663F : 0xD9532F;
}

void prefs_apply_scheme() {
  if (!g_watchingTheme) {
    g_watchingTheme = true;
    static cutefish::base::Subscription sub = cutefish::ui::Theme::changed().connect([] {
      notifyListeners();
    });
    (void)sub;
  }
}

void prefs_changed(er::Store* store) {
  prefs_save(store);
  prefs_apply_scheme();
  notifyListeners();
}

void prefs_on_changed(std::function<void()> cb) {
  g_listeners.push_back(std::move(cb));
}
