// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <adwaita.h>

#include <string>

namespace er { class Store; }

// Opens one reader window for an EPUB. store may be null (nothing is then saved or restored).
// The store must outlive every window.
void reader_window_open(GtkApplication* app, const std::string& path, er::Store* store);
