// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <adwaita.h>

namespace er { class Store; }

// Shows the library window (cover grid), creating it if needed or presenting the existing one.
// The store must outlive the window.
void library_window_show(GtkApplication* app, er::Store* store);
