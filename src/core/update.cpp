// SPDX-License-Identifier: GPL-3.0-or-later
#include "update.h"

#include <sqlite3.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <fstream>

namespace er {
namespace update {

const char* const kLatestReleaseApi = "https://api.github.com/repos/wyn-cmd/Pagewren/releases/latest";
const char* const kReleasePagePrefix = "https://github.com/wyn-cmd/Pagewren/releases/";
const char* const kDownloadPrefix = "https://github.com/wyn-cmd/Pagewren/releases/download/";

namespace {

bool startsWith(const std::string& s, const std::string& p) { return s.compare(0, p.size(), p) == 0; }
bool endsWith(const std::string& s, const std::string& p) {
  return s.size() >= p.size() && s.compare(s.size() - p.size(), p.size(), p) == 0;
}

// "0.7.0" -> {0, 7, 0}; empty when it is not dotted numbers.
std::vector<unsigned long> parts(std::string v) {
  while (!v.empty() && (v[0] == 'v' || v[0] == 'V' || v[0] == ' ')) v.erase(0, 1);
  size_t cut = v.find_first_of("-+");
  if (cut != std::string::npos) v.resize(cut);
  while (!v.empty() && v.back() == ' ') v.pop_back();
  std::vector<unsigned long> out;
  if (v.empty()) return out;
  size_t i = 0;
  while (true) {
    size_t j = v.find('.', i);
    std::string p = v.substr(i, j == std::string::npos ? std::string::npos : j - i);
    if (p.empty() || p.size() > 9 || p.find_first_not_of("0123456789") != std::string::npos) return {};
    out.push_back(std::stoul(p));
    if (j == std::string::npos) break;
    i = j + 1;
  }
  return out;
}

bool plainName(const std::string& n) {
  return !n.empty() && n[0] != '.' && n.find_first_of("/\\:") == std::string::npos;
}

std::string text(sqlite3_stmt* st, int col) {
  const unsigned char* t = sqlite3_column_text(st, col);
  return t ? reinterpret_cast<const char*>(t) : "";
}

}  // namespace

const Asset* Release::find(const std::string& name) const {
  for (auto& a : assets)
    if (a.name == name) return &a;
  return nullptr;
}

bool isNewer(const std::string& current, const std::string& candidate) {
  auto a = parts(current), b = parts(candidate);
  if (a.empty() || b.empty()) return false;
  for (size_t i = 0; i < std::max(a.size(), b.size()); ++i) {
    unsigned long x = i < a.size() ? a[i] : 0, y = i < b.size() ? b[i] : 0;
    if (y > x) return true;
    if (y < x) return false;
  }
  return false;
}

// SQLite already ships a JSON parser and the core links it, so the release JSON goes through it.
Parse parseRelease(const std::string& json, const std::string& current, Release& out) {
  sqlite3* db = nullptr;
  if (sqlite3_open(":memory:", &db) != SQLITE_OK) { sqlite3_close(db); return Parse::Bad; }
  struct Close { sqlite3* d; ~Close() { sqlite3_close(d); } } close{db};
  sqlite3_stmt* st = nullptr;
  const char* head =
      "SELECT json_valid(?1), json_extract(?1,'$.draft'), json_extract(?1,'$.prerelease'), "
      "json_extract(?1,'$.tag_name'), json_extract(?1,'$.html_url')";
  if (sqlite3_prepare_v2(db, head, -1, &st, nullptr) != SQLITE_OK) return Parse::Bad;
  sqlite3_bind_text(st, 1, json.data(), static_cast<int>(json.size()), SQLITE_TRANSIENT);
  if (sqlite3_step(st) != SQLITE_ROW || sqlite3_column_int(st, 0) != 1) { sqlite3_finalize(st); return Parse::Bad; }
  bool draft = sqlite3_column_int(st, 1) != 0, pre = sqlite3_column_int(st, 2) != 0;
  std::string tag = text(st, 3), url = text(st, 4);
  sqlite3_finalize(st);
  if (tag.empty() || !startsWith(url, kReleasePagePrefix)) return Parse::Bad;
  if (draft || pre) return Parse::UpToDate;
  std::string version = tag;
  while (!version.empty() && (version[0] == 'v' || version[0] == 'V')) version.erase(0, 1);
  if (!isNewer(current, version)) return Parse::UpToDate;

  Release r;
  r.version = version;
  r.url = url;
  const char* assets =
      "SELECT json_extract(value,'$.name'), json_extract(value,'$.browser_download_url') "
      "FROM json_each(?1,'$.assets')";
  if (sqlite3_prepare_v2(db, assets, -1, &st, nullptr) == SQLITE_OK) {
    sqlite3_bind_text(st, 1, json.data(), static_cast<int>(json.size()), SQLITE_TRANSIENT);
    while (sqlite3_step(st) == SQLITE_ROW) {
      Asset a{text(st, 0), text(st, 1)};
      if (plainName(a.name) && startsWith(a.url, kDownloadPrefix)) r.assets.push_back(a);
    }
    sqlite3_finalize(st);
  }
  out = r;
  return Parse::Newer;
}

const char* editionName(Edition edition) {
  return edition == Edition::Cuttlefish ? "Cuttlefish" : "GTK4";
}

Edition detectEdition(const std::string& exe) {
  size_t slash = exe.find_last_of("/\\");
  std::string base = slash == std::string::npos ? exe : exe.substr(slash + 1);
  return base.find("cuttlefish") != std::string::npos ? Edition::Cuttlefish : Edition::Gtk4;
}

bool Host::has(const std::string& tool) const { return std::find(tools.begin(), tools.end(), tool) != tools.end(); }

Plan plan(const Host& host, const Release& release) {
  Plan p;
  if (host.arch != "x86_64") return p;
  const std::string& v = release.version;
  const bool cuttlefish = host.edition == Edition::Cuttlefish;
  const std::string appPrefix = cuttlefish ? "Pagewren-Cuttlefish-" : "Pagewren-";
  const std::string pkgPrefix = cuttlefish ? "pagewren-cuttlefish" : "pagewren";
  // The package name is "<name>-<version>-<release>.<dist>.<arch>.rpm" or "<name>_<version>-<release>_<arch>.deb"
  // and the release part and dist tag vary, so match on the fixed ends.
  auto pick = [&](const std::string& prefix, const std::string& suffix) -> const Asset* {
    for (auto& a : release.assets)
      if (startsWith(a.name, prefix) && endsWith(a.name, suffix)) return &a;
    return nullptr;
  };
  const Asset* pkg = nullptr;
  Tool tool = Tool::Apt;
  if (!host.appimage.empty()) {
    pkg = pick(appPrefix + v + "-", "-x86_64.AppImage");
    if (!pkg) return p;
    p.kind = Plan::AppImage;
    p.target = host.appimage;
  } else {
    // A packaged install lives under /usr; /usr/local and build trees are left to the user.
    if (!startsWith(host.exe, "/usr/") || startsWith(host.exe, "/usr/local/")) return p;
    if (host.has("dpkg")) { pkg = pick(pkgPrefix + "_" + v + "-", "_amd64.deb"); tool = Tool::Apt; }
    else if (host.has("dnf")) { pkg = pick(pkgPrefix + "-" + v + "-", ".x86_64.rpm"); tool = Tool::Dnf; }
    else if (host.has("zypper")) { pkg = pick(pkgPrefix + "-" + v + "-", ".x86_64.rpm"); tool = Tool::Zypper; }
    else if (host.has("rpm")) { pkg = pick(pkgPrefix + "-" + v + "-", ".x86_64.rpm"); tool = Tool::Rpm; }
    if (!pkg) return p;
    p.kind = host.pkexec ? Plan::PackageAuto : Plan::Package;
    p.tool = tool;
  }
  const Asset* sum = release.find(pkg->name + ".sha256");
  if (!sum) return Plan();  // no checksum, no automatic route
  p.package = *pkg;
  p.checksum = *sum;
  return p;
}

std::string installCommand(Tool tool, const std::string& file) {
  std::string q = "'";
  for (char c : file) q += c == '\'' ? std::string("'\\''") : std::string(1, c);
  q += "'";
  switch (tool) {
    case Tool::Apt: return "sudo apt install " + q;
    case Tool::Dnf: return "sudo dnf install " + q;
    case Tool::Zypper: return "sudo zypper install " + q;
    default: return "sudo rpm -U " + q;
  }
}

std::string expectedHash(const std::string& sums, const std::string& name) {
  size_t pos = 0;
  while (pos <= sums.size()) {
    size_t end = sums.find('\n', pos);
    std::string line = sums.substr(pos, end == std::string::npos ? std::string::npos : end - pos);
    pos = end == std::string::npos ? sums.size() + 1 : end + 1;
    size_t sp = line.find_first_of(" \t");
    if (sp == std::string::npos) continue;
    std::string hash = line.substr(0, sp), file = line.substr(sp);
    file.erase(0, file.find_first_not_of(" \t*"));
    while (!file.empty() && (file.back() == '\r' || file.back() == ' ')) file.pop_back();
    if (file != name || hash.size() != 64 || hash.find_first_not_of("0123456789abcdefABCDEF") != std::string::npos) continue;
    std::transform(hash.begin(), hash.end(), hash.begin(), [](unsigned char c) { return std::tolower(c); });
    return hash;
  }
  return "";
}

// ---- SHA-256 (FIPS 180-4) ----
namespace {
const uint32_t K[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5, 0xd807aa98,
    0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786,
    0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da, 0x983e5152, 0xa831c66d, 0xb00327c8,
    0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13,
    0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85, 0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819,
    0xd6990624, 0xf40e3585, 0x106aa070, 0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a,
    0x5b9cca4f, 0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7,
    0xc67178f2};

inline uint32_t rotr(uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }

struct Sha {
  uint32_t h[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
  uint8_t buf[64];
  size_t fill = 0;
  uint64_t total = 0;
  void block(const uint8_t* p) {
    uint32_t w[64];
    for (int i = 0; i < 16; ++i) w[i] = uint32_t(p[4 * i]) << 24 | uint32_t(p[4 * i + 1]) << 16 | uint32_t(p[4 * i + 2]) << 8 | p[4 * i + 3];
    for (int i = 16; i < 64; ++i) {
      uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
      uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
      w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], hh = h[7];
    for (int i = 0; i < 64; ++i) {
      uint32_t t1 = hh + (rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25)) + ((e & f) ^ (~e & g)) + K[i] + w[i];
      uint32_t t2 = (rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));
      hh = g; g = f; f = e; e = d + t1; d = c; c = b; b = a; a = t1 + t2;
    }
    h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
  }
  void add(const uint8_t* p, size_t n) {
    total += n;
    while (n) {
      size_t take = std::min(n, 64 - fill);
      std::copy(p, p + take, buf + fill);
      fill += take; p += take; n -= take;
      if (fill == 64) { block(buf); fill = 0; }
    }
  }
  std::string finish() {
    uint64_t bits = total * 8;
    uint8_t pad = 0x80;
    add(&pad, 1);
    uint8_t zero = 0;
    while (fill != 56) add(&zero, 1);
    uint8_t len[8];
    for (int i = 0; i < 8; ++i) len[i] = uint8_t(bits >> (56 - 8 * i));
    add(len, 8);
    char hex[65];
    for (int i = 0; i < 8; ++i) std::snprintf(hex + 8 * i, 9, "%08x", h[i]);
    return hex;
  }
};
}  // namespace

std::string sha256(const std::string& data) {
  Sha s;
  s.add(reinterpret_cast<const uint8_t*>(data.data()), data.size());
  return s.finish();
}

std::string fileSha256(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) return "";
  Sha s;
  std::vector<char> buf(64 * 1024);
  while (in.read(buf.data(), static_cast<std::streamsize>(buf.size())) || in.gcount() > 0)
    s.add(reinterpret_cast<const uint8_t*>(buf.data()), static_cast<size_t>(in.gcount()));
  if (in.bad()) return "";
  return s.finish();
}

}  // namespace update
}  // namespace er
