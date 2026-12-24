// SPDX-License-Identifier: GPL-3.0-or-later
#include <zlib.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "cbz.h"
#include "epub_util.h"

namespace fs = std::filesystem;

#define CHECK(expr)                                                                         \
  do {                                                                                      \
    if (!(expr)) {                                                                          \
      std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr);                  \
      return 1;                                                                             \
    }                                                                                       \
  } while (0)

static std::string readAll(const fs::path& p) {
  std::ifstream in(p, std::ios::binary);
  return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

static std::string makeFakePng(uint8_t tag) {
  std::string s = "\x89PNG\r\n\x1a\n";
  s.append(24, char(tag));
  return s;
}

static void addDeflated(std::string& buf, std::vector<std::tuple<std::string, uint32_t, uint32_t, uint32_t, uint32_t>>& recs,
                        const std::string& name, const std::string& raw) {
  auto le16 = [](std::string& s, uint32_t v) { s.push_back(char(v)); s.push_back(char(v >> 8)); };
  auto le32 = [&](std::string& s, uint32_t v) { le16(s, v & 0xFFFF); le16(s, v >> 16); };

  uint32_t crc = uint32_t(crc32(0, reinterpret_cast<const Bytef*>(raw.data()), uInt(raw.size())));
  z_stream zs{};
  deflateInit2(&zs, Z_DEFAULT_COMPRESSION, Z_DEFLATED, -MAX_WBITS, 8, Z_DEFAULT_STRATEGY);
  std::string comp(raw.size() + 64, '\0');
  zs.next_in = reinterpret_cast<Bytef*>(const_cast<char*>(raw.data()));
  zs.avail_in = uInt(raw.size());
  zs.next_out = reinterpret_cast<Bytef*>(comp.data());
  zs.avail_out = uInt(comp.size());
  deflate(&zs, Z_FINISH);
  comp.resize(size_t(zs.total_out));
  deflateEnd(&zs);

  uint32_t off = uint32_t(buf.size());
  recs.emplace_back(name, crc, uint32_t(comp.size()), uint32_t(raw.size()), off);
  le32(buf, 0x04034B50);
  le16(buf, 20); le16(buf, 0x0800); le16(buf, 8); le16(buf, 0); le16(buf, 0x21);
  le32(buf, crc); le32(buf, uint32_t(comp.size())); le32(buf, uint32_t(raw.size()));
  le16(buf, uint32_t(name.size())); le16(buf, 0);
  buf += name;
  buf += comp;
}

static void writeMixedCbz(const fs::path& dst) {
  auto le16 = [](std::string& s, uint32_t v) { s.push_back(char(v)); s.push_back(char(v >> 8)); };
  auto le32 = [&](std::string& s, uint32_t v) { le16(s, v & 0xFFFF); le16(s, v >> 16); };

  // Build an archive with page10.png (deflated), page2.png (stored), page1.png (deflated),
  // plus ignored metadata files.
  std::string buf;
  std::vector<std::tuple<std::string, uint32_t, uint32_t, uint32_t, uint32_t>> recs;
  auto addStored = [&](const std::string& name, const std::string& raw) {
    uint32_t crc = uint32_t(crc32(0, reinterpret_cast<const Bytef*>(raw.data()), uInt(raw.size())));
    uint32_t off = uint32_t(buf.size());
    recs.emplace_back(name, crc, uint32_t(raw.size()), uint32_t(raw.size()), off);
    le32(buf, 0x04034B50);
    le16(buf, 20); le16(buf, 0x0800); le16(buf, 0); le16(buf, 0); le16(buf, 0x21);
    le32(buf, crc); le32(buf, uint32_t(raw.size())); le32(buf, uint32_t(raw.size()));
    le16(buf, uint32_t(name.size())); le16(buf, 0);
    buf += name;
    buf += raw;
  };

  addDeflated(buf, recs, "page10.png", makeFakePng(10));
  addStored("page2.png", makeFakePng(2));
  addDeflated(buf, recs, "page1.png", makeFakePng(1));
  addStored("ComicInfo.xml", "<ComicInfo/>");
  addStored("__MACOSX/._page1.png", "junk");
  addStored("._page2.png", "junk");

  uint32_t cdOff = uint32_t(buf.size());
  for (auto& [name, crc, csize, usize, off] : recs) {
    bool isStored = (name == "page2.png" || name == "ComicInfo.xml" || name.find("._") != std::string::npos);
    le32(buf, 0x02014B50);
    le16(buf, 20); le16(buf, 20); le16(buf, 0x0800); le16(buf, isStored ? 0 : 8); le16(buf, 0); le16(buf, 0x21);
    le32(buf, crc); le32(buf, csize); le32(buf, usize);
    le16(buf, uint32_t(name.size())); le16(buf, 0); le16(buf, 0); le16(buf, 0); le16(buf, 0);
    le32(buf, 0); le32(buf, off);
    buf += name;
  }
  uint32_t cdSize = uint32_t(buf.size()) - cdOff;
  le32(buf, 0x06054B50);
  le16(buf, 0); le16(buf, 0); le16(buf, uint16_t(recs.size())); le16(buf, uint16_t(recs.size()));
  le32(buf, cdSize); le32(buf, cdOff); le16(buf, 0);

  std::ofstream out(dst, std::ios::binary | std::ios::trunc);
  out.write(buf.data(), std::streamsize(buf.size()));
}

int main() {
  fs::path dir = fs::temp_directory_path() / "er_cbz_test";
  std::error_code ec;
  fs::remove_all(dir, ec);
  fs::create_directories(dir, ec);

  // Non-CBZ paths pass straight through cbzResolve.
  CHECK(er::cbzResolve((dir / "book.epub").string()) == (dir / "book.epub").string());
  // Real EPUBs (ZIPs containing META-INF/container.xml) also pass straight through.
  fs::path realEpub = dir / "real.epub";
  {
    er::detail::ZipOut z;
    z.add("mimetype", "application/epub+zip");
    z.add("META-INF/container.xml", "<container/>");
    z.add("OEBPS/cover.png", makeFakePng(9));
    CHECK(er::detail::writeFileAtomically(realEpub.string(), z.finish()));
  }
  CHECK(er::cbzResolve(realEpub.string()) == realEpub.string());

  // Missing file fails cleanly.
  std::string err;
  CHECK(!er::cbzToEpub((dir / "missing.cbz").string(), (dir / "out.epub").string(), &err));
  CHECK(!err.empty());

  // Empty ZIP (no images) fails cleanly.
  fs::path emptyCbz = dir / "empty.cbz";
  {
    er::detail::ZipOut z;
    z.add("readme.txt", "no images here");
    CHECK(er::detail::writeFileAtomically(emptyCbz.string(), z.finish()));
  }
  CHECK(!er::cbzToEpub(emptyCbz.string(), (dir / "out.epub").string(), &err));

  // Valid CBZ with mixed stored + deflated images and out-of-order names.
  fs::path cbz = dir / "My Comic.cbz";
  writeMixedCbz(cbz);
  fs::path epub = dir / "out.epub";
  CHECK(er::cbzToEpub(cbz.string(), epub.string(), &err));

  std::string epubBytes = readAll(epub);
  CHECK(epubBytes.find("OEBPS/p0000.xhtml") != std::string::npos);
  CHECK(epubBytes.find("OEBPS/p0001.xhtml") != std::string::npos);
  CHECK(epubBytes.find("OEBPS/p0002.xhtml") != std::string::npos);
  CHECK(epubBytes.find("OEBPS/p0003.xhtml") == std::string::npos);  // ignored metadata excluded
  CHECK(epubBytes.find("My Comic") != std::string::npos);
  // Natural order: page1 (tag 1) before page2 (tag 2) before page10 (tag 10).
  size_t pos1 = epubBytes.find(makeFakePng(1));
  size_t pos2 = epubBytes.find(makeFakePng(2));
  size_t pos10 = epubBytes.find(makeFakePng(10));
  CHECK(pos1 != std::string::npos && pos2 != std::string::npos && pos10 != std::string::npos);
  CHECK(pos1 < pos2 && pos2 < pos10);

  // cbzResolve caches inside XDG_CACHE_HOME, even when the copy has an .epub extension (library copy).
  setenv("XDG_CACHE_HOME", (dir / "cache").string().c_str(), 1);
  std::string r1 = er::cbzResolve(cbz.string());
  std::string r2 = er::cbzResolve(cbz.string());
  CHECK(r1 != cbz.string() && r1 == r2 && fs::exists(r1));
  fs::path renamed = dir / "deadbeef.epub";
  fs::copy_file(cbz, renamed, fs::copy_options::overwrite_existing, ec);
  CHECK(!ec);
  std::string r3 = er::cbzResolve(renamed.string());
  CHECK(r3 == r1);

  fs::remove_all(dir, ec);
  std::puts("cbz ok");
  return 0;
}
