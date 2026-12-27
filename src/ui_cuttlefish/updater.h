// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

namespace cutefish::ui {
class Window;
}

namespace er {
class Store;
}

void updater_start(cutefish::ui::Window* parent, er::Store* store);
void updater_check_now(cutefish::ui::Window* parent, er::Store* store);
