// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <string>

namespace cutefish::ui {
class Window;
}

namespace er {
class Store;
}

void library_show(er::Store* store);
void library_refresh();
void library_prompt_import(cutefish::ui::Window* parent, bool openImported = false);
