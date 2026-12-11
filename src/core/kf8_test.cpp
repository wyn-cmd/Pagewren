// SPDX-License-Identifier: GPL-3.0-or-later
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "kf8.h"

namespace fs = std::filesystem;

#define CHECK(c) do { if (!(c)) { std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #c); return 1; } } while (0)

namespace {

void put32(std::string& s, size_t off, uint32_t v) {
  s[off] = char((v >> 24) & 0xFF);
  s[off + 1] = char((v >> 16) & 0xFF);
  s[off + 2] = char((v >> 8) & 0xFF);
  s[off + 3] = char(v & 0xFF);
}

void put16(std::string& s, size_t off, uint16_t v) {
  s[off] = char((v >> 8) & 0xFF);
  s[off + 1] = char(v & 0xFF);
}

// Minimal PalmDB wrapping a single record 0.
std::string makePdb(const std::string& r0) {
  size_t off0 = 78 + 8;
  std::string out(off0, '\0');
  out.replace(60, 8, "BOOKMOBI");
  put16(out, 76, 1);       // 1 record
  put32(out, 78, uint32_t(off0));
  out += r0;
  return out;
}

void writeFile(const fs::path& p, const std::string& data) {
  std::ofstream out(p, std::ios::binary | std::ios::trunc);
  out.write(data.data(), std::streamsize(data.size()));
}

}  // namespace

int main() {
  fs::path dir = fs::temp_directory_path() / "er_kf8_test";
  fs::remove_all(dir);
  fs::create_directories(dir);

  std::string err;
  CHECK(!er::kf8ToEpub((dir / "missing.azw3").string(), (dir / "out.epub").string(), &err));
  CHECK(!err.empty());

  // Non-Kindle input falls back to itself in kf8Resolve and fails kf8ToEpub.
  fs::path plain = dir / "plain.epub";
  writeFile(plain, "not a pdb");
  CHECK(er::kf8Resolve(plain.string()) == plain.string());
  err.clear();
  CHECK(!er::kf8ToEpub(plain.string(), (dir / "out.epub").string(), &err));
  CHECK(!err.empty());

  // A MOBI 6 record 0 (version 6 at offset 36) is left to crengine.
  std::string mobi6(132, '\0');
  mobi6.replace(16, 4, "MOBI");
  put32(mobi6, 36, 6);
  fs::path mobiPath = dir / "book.mobi";
  writeFile(mobiPath, makePdb(mobi6));
  CHECK(er::kf8Resolve(mobiPath.string()) == mobiPath.string());
  err.clear();
  CHECK(!er::kf8ToEpub(mobiPath.string(), (dir / "out.epub").string(), &err));
  CHECK(!err.empty());

  // Malformed KF8 header with wrapped fullName / EXTH offsets must fail cleanly, not crash.
  std::string badKf8(256, '\0');
  badKf8.replace(16, 4, "MOBI");
  put32(badKf8, 20, 0xFFFFFFF0u);  // hlen near UINT32_MAX
  put32(badKf8, 36, 8);            // KF8
  put32(badKf8, 84, 16);
  put32(badKf8, 88, 0xFFFFFFFCu);  // fullName length wraparound
  put32(badKf8, 128, 0x40);        // EXTH flag set
  fs::path badPath = dir / "bad.azw3";
  writeFile(badPath, makePdb(badKf8));
  err.clear();
  CHECK(!er::kf8ToEpub(badPath.string(), (dir / "out.epub").string(), &err));
  CHECK(!err.empty());
  CHECK(er::kf8Resolve(badPath.string()) == badPath.string());

  fs::remove_all(dir);
  std::puts("kf8 ok");
  return 0;
}
