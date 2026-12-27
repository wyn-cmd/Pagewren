// SPDX-License-Identifier: GPL-3.0-or-later
// User preferences for the Cuttlefish frontend. Uses the exact same SQLite keys as the GTK4 frontend.
#pragma once

#include <cstdint>
#include <functional>

namespace cutefish::ui {
class Window;
}

namespace er {
class Store;
}

enum PrefTheme { THEME_SYSTEM = 0, THEME_LIGHT = 1, THEME_DARK = 2, THEME_SEPIA = 3 };
enum ErTurnStyle { ER_TURN_NONE = 0, ER_TURN_SLIDE = 1, ER_TURN_FLIP = 2 };

struct Prefs {
  int turnStyle = ER_TURN_SLIDE;  // ErTurnStyle
  int theme = THEME_SYSTEM;       // PrefTheme
  int fontChoice = 0;
  int lineSpacing = 100;          // percent, 100..200
  int margin = 48;                // CSS px, 16..120
  bool justify = false;
  bool hyphenate = true;
  bool updateCheck = true;
  bool adaptiveComicBg = true;    // match comic/image-only letterbox area to page edge colour
  int pageLayout = 2;             // 0: auto, 1: one page, 2: two pages when they fit
};

struct ThemeColors {
  uint32_t text, background;
};

Prefs& prefs();
void prefs_load(er::Store* store);
void prefs_save(er::Store* store);

int prefs_font_count();
const char* prefs_font_label(int choice);
const char* prefs_font_family(int choice);

bool prefs_is_dark();
ThemeColors prefs_theme_colors_for(int theme);
bool prefs_animations_on();
uint32_t prefs_accent_color();

void prefs_apply_scheme();
void prefs_changed(er::Store* store);

void preferences_show(cutefish::ui::Window* parent, er::Store* store);

// Registers a listener called whenever preferences or the system colour scheme change.
void prefs_on_changed(std::function<void()> cb);
