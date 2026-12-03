// SPDX-License-Identifier: GPL-3.0-or-later
// er-kf8 book.azw3 out.epub: converts a KF8 (AZW3) book to EPUB, as the app does internally.
#include <cstdio>
#include <string>

#include "kf8.h"

int main(int argc, char** argv) {
  if (argc < 3) { std::fprintf(stderr, "usage: %s book.azw3 out.epub\n", argv[0]); return 2; }
  std::string err;
  if (!er::kf8ToEpub(argv[1], argv[2], &err)) { std::fprintf(stderr, "er-kf8: %s\n", err.c_str()); return 1; }
  return 0;
}
