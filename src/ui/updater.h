// SPDX-License-Identifier: GPL-3.0-or-later
// Self-update from the GitHub releases page: a banner in the library window, an automatic check at most
// once a day, and a "check now" for the preferences. Installing needs a click on the banner.
#pragma once
#include <adwaita.h>

namespace er { class Store; }

// A banner for the library window. Hidden until a newer release is found. Starts the automatic check when
// it is due and the preference is on.
GtkWidget* updater_banner_new(GtkWindow* window, er::Store* store);

// Checks now, whatever the schedule. done runs on the main thread with a one-line result.
void updater_check_now(er::Store* store, void (*done)(const char* status, void* user), void* user);
