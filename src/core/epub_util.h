// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Shared internal helpers for converting non-EPUB formats (KF8/AZW3, CBZ) into cached EPUBs.
#include <unistd.h>
#include <zlib.h>

#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

namespace er::detail {

inline std::string xmlEscape(const std::string& s) {
  std::string o;
  o.reserve(s.size());
  for (char c : s) {
    switch (c) {
      case '&': o += "&amp;"; break;
      case '<': o += "&lt;"; break;
      case '>': o += "&gt;"; break;
      case '"': o += "&quot;"; break;
      default: o += c;
    }
  }
  return o;
}

inline uint64_t fnv1a(const void* data, size_t len, uint64_t h = 1469598103934665603ULL) {
  const auto* p = static_cast<const unsigned char*>(data);
  for (size_t i = 0; i < len; ++i) {
    h ^= p[i];
    h *= 1099511628211ULL;
  }
  return h;
}

inline uint64_t fnv1a(const std::string& s, uint64_t h = 1469598103934665603ULL) {
  return fnv1a(s.data(), s.size(), h);
}

inline bool hashFile(const std::string& path, uint64_t& outHash, uint64_t& outSize) {
  std::ifstream in(path, std::ios::binary);
  if (!in) return false;
  uint64_t h = fnv1a("pagewren", 8);
  uint64_t total = 0;
  char buf[65536];
  while (in) {
    in.read(buf, sizeof buf);
    std::streamsize n = in.gcount();
    if (n <= 0) break;
    h = fnv1a(buf, static_cast<size_t>(n), h);
    total += static_cast<uint64_t>(n);
  }
  if (!in.eof()) return false;
  outHash = h;
  outSize = total;
  return true;
}

inline std::filesystem::path resolveCacheDir(const char* subdir) {
  const char* xdg = std::getenv("XDG_CACHE_HOME");
  const char* home = std::getenv("HOME");
  if (xdg && *xdg) return std::filesystem::path(xdg) / "pagewren" / subdir;
  if (home && *home) return std::filesystem::path(home) / ".cache/pagewren" / subdir;
  std::error_code ec;
  auto tmp = std::filesystem::temp_directory_path(ec);
  if (ec) return {};
  return tmp / (std::string("pagewren-") + subdir + "-" + std::to_string(::getuid()));
}

inline std::string tempPartPath(const std::string& dst) {
  static std::atomic<uint64_t> seq{0};
  return dst + ".part" + std::to_string(::getpid()) + "-" + std::to_string(seq.fetch_add(1, std::memory_order_relaxed));
}

inline bool writeFileAtomically(const std::string& dst, const std::string& bytes) {
  std::string part = tempPartPath(dst);
  std::error_code ec;
  {
    std::ofstream out(part, std::ios::binary | std::ios::trunc);
    out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    out.flush();
    if (!out) {
      std::filesystem::remove(part, ec);
      return false;
    }
  }
  std::filesystem::rename(part, dst, ec);
  if (ec) {
    std::filesystem::remove(part, ec);
    return false;
  }
  return true;
}

// Stored (uncompressed) ZIP writer that streams directly to an output stream.
class ZipWriter {
 public:
  explicit ZipWriter(std::ostream& out) : out_(out) {}

  void add(const std::string& name, const std::string& data) {
    add(name, data.data(), data.size());
  }

  void add(const std::string& name, const char* data, size_t size) {
    uint32_t crc = static_cast<uint32_t>(crc32(0, reinterpret_cast<const Bytef*>(data), static_cast<uInt>(size)));
    recs_.push_back({name, crc, static_cast<uint32_t>(size), pos_});
    uint8_t hdr[30]{};
    putLe32(hdr + 0, 0x04034B50);
    putLe16(hdr + 4, 20);
    putLe16(hdr + 6, 0x0800);  // UTF-8 filename flag
    putLe16(hdr + 8, 0);       // stored
    putLe16(hdr + 12, 0x21);
    putLe32(hdr + 14, crc);
    putLe32(hdr + 18, static_cast<uint32_t>(size));
    putLe32(hdr + 22, static_cast<uint32_t>(size));
    putLe16(hdr + 26, static_cast<uint32_t>(name.size()));
    out_.write(reinterpret_cast<const char*>(hdr), sizeof hdr);
    out_.write(name.data(), static_cast<std::streamsize>(name.size()));
    if (size > 0) out_.write(data, static_cast<std::streamsize>(size));
    pos_ += static_cast<uint32_t>(sizeof hdr + name.size() + size);
  }

  bool finish() {
    uint32_t cdOff = pos_;
    std::string cd;
    cd.reserve(recs_.size() * 64 + 22);
    for (const Rec& r : recs_) {
      uint8_t chdr[46]{};
      putLe32(chdr + 0, 0x02014B50);
      putLe16(chdr + 4, 20);
      putLe16(chdr + 6, 20);
      putLe16(chdr + 8, 0x0800);
      putLe16(chdr + 10, 0);
      putLe16(chdr + 14, 0x21);
      putLe32(chdr + 16, r.crc);
      putLe32(chdr + 20, r.size);
      putLe32(chdr + 24, r.size);
      putLe16(chdr + 28, static_cast<uint32_t>(r.name.size()));
      putLe32(chdr + 42, r.off);
      cd.append(reinterpret_cast<const char*>(chdr), sizeof chdr);
      cd += r.name;
    }
    uint8_t eocd[22]{};
    putLe32(eocd + 0, 0x06054B50);
    putLe16(eocd + 8, static_cast<uint32_t>(recs_.size()));
    putLe16(eocd + 10, static_cast<uint32_t>(recs_.size()));
    putLe32(eocd + 12, static_cast<uint32_t>(cd.size()));
    putLe32(eocd + 16, cdOff);
    cd.append(reinterpret_cast<const char*>(eocd), sizeof eocd);
    out_.write(cd.data(), static_cast<std::streamsize>(cd.size()));
    out_.flush();
    return static_cast<bool>(out_);
  }

 private:
  struct Rec {
    std::string name;
    uint32_t crc, size, off;
  };
  static void putLe16(uint8_t* p, uint32_t v) {
    p[0] = static_cast<uint8_t>(v & 0xFF);
    p[1] = static_cast<uint8_t>((v >> 8) & 0xFF);
  }
  static void putLe32(uint8_t* p, uint32_t v) {
    putLe16(p, v & 0xFFFF);
    putLe16(p + 2, v >> 16);
  }
  std::ostream& out_;
  std::vector<Rec> recs_;
  uint32_t pos_ = 0;
};

struct ZipOut {
  std::ostringstream ss{std::ios::binary};
  ZipWriter w{ss};
  void add(const std::string& name, const std::string& data) { w.add(name, data); }
  std::string finish() {
    w.finish();
    return ss.str();
  }
};

struct ImageKind {
  const char* ext;
  const char* mime;
};

inline bool detectImageKind(const std::string& r, ImageKind& k) {
  if (r.size() > 3 && static_cast<uint8_t>(r[0]) == 0xFF && static_cast<uint8_t>(r[1]) == 0xD8) {
    k = {"jpg", "image/jpeg"};
    return true;
  }
  if (r.size() >= 4 && r.compare(0, 4, "\x89PNG") == 0) {
    k = {"png", "image/png"};
    return true;
  }
  if (r.size() >= 4 && r.compare(0, 4, "GIF8") == 0) {
    k = {"gif", "image/gif"};
    return true;
  }
  if (r.size() >= 12 && r.compare(0, 4, "RIFF") == 0 && r.compare(8, 4, "WEBP") == 0) {
    k = {"webp", "image/webp"};
    return true;
  }
  if (r.size() > 14 && r.compare(0, 2, "BM") == 0) {
    k = {"bmp", "image/bmp"};
    return true;
  }
  return false;
}

}  // namespace er::detail
