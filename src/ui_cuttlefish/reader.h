// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <string>

namespace er {
class Store;
}

void reader_open(const std::string& path, er::Store* store);
void reader_prefs_changed();
int reader_open_count();
