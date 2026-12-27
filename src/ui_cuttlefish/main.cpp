// SPDX-License-Identifier: GPL-3.0-or-later
#include <cstdio>
#include <memory>
#include <string>

#include "library.h"
#include "prefs.h"
#include "reader.h"
#include "store.h"
#include "ui/application.h"

int main(int argc, char** argv) {
  cutefish::ui::Application app(argc, argv);
  app.setApplicationId("io.github.wyn-cmd.Pagewren.Cuttlefish");
  // Wait for the toolkit's font loader thread before crengine uses fontconfig on a worker thread.
  (void)app.text();

  std::unique_ptr<er::Store> store = er::Store::open(er::Store::defaultPath());
  if (!store) {
    std::fprintf(stderr, "pagewren-cuttlefish: could not open store at %s\n", er::Store::defaultPath().c_str());
    return 1;
  }

  prefs_load(store.get());
  prefs_apply_scheme();
  prefs_on_changed([] { reader_prefs_changed(); });

  bool openedBook = false;
  for (int i = 1; i < argc; ++i) {
    std::string arg = argv[i];
    if (!arg.empty() && arg[0] != '-') {
      reader_open(arg, store.get());
      openedBook = true;
    }
  }
  if (!openedBook) library_show(store.get());

  return app.run();
}
