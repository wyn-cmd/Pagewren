// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <adwaita.h>

#include <string>

namespace er { class Store; }

// Opens one reader window for an EPUB and returns it. If that book is already open in a window,
// that window is presented instead (two windows on one book would fight over the saved position).
// store may be null (nothing is then saved or restored). The store must outlive every window.
GtkWidget* reader_window_open(GtkApplication* app, const std::string& path, er::Store* store);

// Re-applies the shared preferences (theme colours, text settings, page-turn style) to every open reader.
void reader_prefs_changed();

// Closes the reader window for this book, if one is open. Does not save anything.
void reader_window_close(const std::string& path);
