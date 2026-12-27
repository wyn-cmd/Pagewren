// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

namespace cutefish::ui {
class Window;
}

namespace er {
class Store;
}

void statistics_show(cutefish::ui::Window* parent, er::Store* store);
