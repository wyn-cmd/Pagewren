// SPDX-License-Identifier: GPL-3.0-or-later
// User preferences, shared by every window. Stored in the database as integer settings.
#pragma once
#include <adwaita.h>

#include <cstdint>

#include "pageview.h"

namespace er { class Store; }

enum PrefTheme { THEME_SYSTEM = 0, THEME_LIGHT = 1, THEME_DARK = 2, THEME_SEPIA = 3 };

struct Prefs {
  int turnStyle = ER_TURN_SLIDE;  // ErTurnStyle
  int theme = THEME_SYSTEM;       // PrefTheme
  int fontChoice = 0;             // index into the table in prefs.cpp
  int lineSpacing = 100;          // percent, 100..200
  int margin = 48;                // CSS px, 16..120
  bool justify = false;
  bool hyphenate = true;          // break words at line ends, using the book's language dictionary
  bool updateCheck = true;        // look for a newer release on GitHub about once a day
  int pageLayout = 2;             // 0: two pages when the window is wide, 1: one page, 2: two pages when they fit
};

struct ThemeColors {
  uint32_t text, background;
};

Prefs& prefs();
void prefs_load(er::Store* store);
void prefs_save(er::Store* store);

int prefs_font_count();
const char* prefs_font_label(int choice);
const char* prefs_font_family(int choice);  // fontconfig pattern

// Colours the reader should use now (resolves "system" through the current light or dark style).
ThemeColors prefs_theme_colors();

// Page colours for one theme (a PrefTheme value; THEME_SYSTEM follows the current style).
ThemeColors prefs_theme_colors_for(int theme);

// Whether page turns may animate: the style is not "none" and the desktop has animations enabled
// (GNOME's reduce-motion setting turns gtk-enable-animations off).
bool prefs_animations_on();

// The accent colour for the current style, as 0xRRGGBB: coral orange.
uint32_t prefs_accent_color();

// Sets the application colour scheme from the theme and starts following the system style once.
void prefs_apply_scheme();

// Called after any change: saves, applies the scheme, and tells the open readers to update.
void prefs_changed(er::Store* store);

// Preferences dialog, presented over `parent`.
void preferences_show(GtkWidget* parent, er::Store* store);
