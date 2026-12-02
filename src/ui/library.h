// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <adwaita.h>

#include <string>
#include <vector>

namespace er { class Store; }

// Shows the library window (cover grid), creating it if needed or presenting the existing one.
// The store must outlive the window.
void library_window_show(GtkApplication* app, er::Store* store);

// Adds the files to the library (showing the library window), then opens each one in a reader from
// the library copy. Used for "open with Pagewren" from a file manager.
void library_add_and_open(GtkApplication* app, er::Store* store, const std::vector<std::string>& files);
