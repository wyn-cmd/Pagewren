// SPDX-License-Identifier: GPL-3.0-or-later
// er-define word...: looks words up in the installed StarDict dictionaries and prints the answers.
// PAGEWREN_DICT_PATH (colon separated) overrides the folders searched.
#include <chrono>
#include <cstdio>

#include "dict.h"

int main(int argc, char** argv) {
  er::Dictionaries d;
  auto t0 = std::chrono::steady_clock::now();
  const auto& list = d.list();
  std::printf("%zu dictionar%s:\n", list.size(), list.size() == 1 ? "y" : "ies");
  for (auto& i : list) std::printf("  %s (%u words) %s\n", i.name.c_str(), i.words, i.path.c_str());
  if (list.empty()) {
    std::printf("searched:\n");
    for (auto& s : er::Dictionaries::searchDirs()) std::printf("  %s\n", s.c_str());
  }
  for (int i = 1; i < argc; ++i) {
    auto t = std::chrono::steady_clock::now();
    auto r = d.lookup(argv[i]);
    double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t).count();
    std::printf("\n== %s: %zu result%s (%.1f ms)\n", argv[i], r.size(), r.size() == 1 ? "" : "s", ms);
    for (auto& e : r) std::printf("[%s] %s\n%s\n", e.dictionary.c_str(), e.headword.c_str(), e.text.substr(0, 400).c_str());
  }
  (void)t0;
  return 0;
}
