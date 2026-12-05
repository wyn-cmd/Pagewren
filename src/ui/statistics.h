// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <adwaita.h>

namespace er { class Store; }

// Reading statistics dialog (one per process), presented over parent. It reads the store each time it is shown.
void statistics_show(GtkWidget* parent, er::Store* store);
