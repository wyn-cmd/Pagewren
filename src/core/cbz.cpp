// SPDX-License-Identifier: GPL-3.0-or-later
#include "cbz.h"
#include "epub_util.h"

#include <zlib.h>

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace er {
namespace {

constexpr int kConverterVersion = 1;  // bump to invalidate cached conversions
constexpr size_t kMaxEntryBytes = 128 * 1024 * 1024;  // 128 MiB guard per image
constexpr uint64_t kEocdScanMax = 65557;              // 22-byte EOCD + 65535-byte max comment

struct Fail : std::runtime_error {
  using std::runtime_error::runtime_error;
};

uint16_t le16(const uint8_t* p) { return uint16_t(p[0]) | (uint16_t(p[1]) << 8); }
uint32_t le32(const uint8_t* p) {
  return uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
}

std::string lowerAscii(std::string s) {
  for (char& c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
  return s;
}

bool hasZipMagic(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  char magic[4];
  return in.read(magic, sizeof magic) && magic[0] == 'P' && magic[1] == 'K' &&
         magic[2] == 0x03 && magic[3] == 0x04;
}

bool imageKindFromExt(const std::string& name, detail::ImageKind& out) {
  std::string ext = lowerAscii(std::filesystem::path(name).extension().string());
  if (ext == ".jpg" || ext == ".jpeg") { out = {"jpg", "image/jpeg"}; return true; }
  if (ext == ".png") { out = {"png", "image/png"}; return true; }
  if (ext == ".webp") { out = {"webp", "image/webp"}; return true; }
  if (ext == ".gif") { out = {"gif", "image/gif"}; return true; }
  if (ext == ".bmp") { out = {"bmp", "image/bmp"}; return true; }
  return false;
}

bool isIgnoredZipPath(const std::string& name) {
  if (name.empty() || name.back() == '/') return true;
  if (name.rfind("__MACOSX/", 0) == 0 || name.find("/__MACOSX/") != std::string::npos) return true;
  std::string base = std::filesystem::path(name).filename().string();
  if (base.empty() || base.rfind("._", 0) == 0) return true;
  return false;
}

// Natural ordering so page2.jpg precedes page10.jpg (case-insensitive, no integer overflow).
bool naturalLess(const std::string& a, const std::string& b) {
  size_t i = 0, j = 0;
  while (i < a.size() && j < b.size()) {
    bool da = std::isdigit(static_cast<unsigned char>(a[i])) != 0;
    bool db = std::isdigit(static_cast<unsigned char>(b[j])) != 0;
    if (da && db) {
      size_t i0 = i, j0 = j;
      while (i < a.size() && std::isdigit(static_cast<unsigned char>(a[i]))) ++i;
      while (j < b.size() && std::isdigit(static_cast<unsigned char>(b[j]))) ++j;
      size_t si = i0, sj = j0;
      while (si < i && a[si] == '0') ++si;
      while (sj < j && b[sj] == '0') ++sj;
      size_t la = i - si, lb = j - sj;
      if (la != lb) return la < lb;
      int cmp = a.compare(si, la, b, sj, lb);
      if (cmp != 0) return cmp < 0;
      // Same numeric value: fewer leading zeros sorts first.
      if (i - i0 != j - j0) return (i - i0) < (j - j0);
      continue;
    }
    unsigned char ca = static_cast<unsigned char>(std::tolower(static_cast<unsigned char>(a[i])));
    unsigned char cb = static_cast<unsigned char>(std::tolower(static_cast<unsigned char>(b[j])));
    if (ca != cb) return ca < cb;
    ++i;
    ++j;
  }
  return a.size() < b.size();
}

struct ZipEntry {
  std::string name;
  uint16_t method = 0;
  uint32_t compSize = 0;
  uint32_t uncompSize = 0;
  uint64_t localHeaderOff = 0;
  detail::ImageKind kind{};
};

std::vector<ZipEntry> listImageEntries(std::ifstream& in, uint64_t fileSize, bool* isEpub = nullptr) {
  if (isEpub) *isEpub = false;
  if (fileSize < 22) throw Fail("file is too small to be a CBZ archive");
  uint64_t scanLen = std::min(fileSize, kEocdScanMax);
  uint64_t scanOff = fileSize - scanLen;
  std::string tail(static_cast<size_t>(scanLen), '\0');
  in.seekg(static_cast<std::streamoff>(scanOff));
  if (!in.read(tail.data(), static_cast<std::streamsize>(scanLen))) throw Fail("cannot read archive trailer");

  size_t eocdPos = std::string::npos;
  const auto* tb = reinterpret_cast<const uint8_t*>(tail.data());
  for (size_t i = tail.size() - 22;; --i) {
    if (le32(tb + i) == 0x06054B50) {
      eocdPos = i;
      break;
    }
    if (i == 0) break;
  }
  if (eocdPos == std::string::npos) throw Fail("not a valid ZIP/CBZ archive");

  uint16_t entriesCount = le16(tb + eocdPos + 10);
  uint32_t cdSize = le32(tb + eocdPos + 12);
  uint32_t cdOff = le32(tb + eocdPos + 16);
  if (cdOff == 0xFFFFFFFFu || cdSize == 0xFFFFFFFFu) throw Fail("ZIP64 archives are not supported");
  if (uint64_t(cdOff) + uint64_t(cdSize) > fileSize) throw Fail("corrupt ZIP central directory");

  std::string cd(cdSize, '\0');
  in.seekg(static_cast<std::streamoff>(cdOff));
  if (!in.read(cd.data(), static_cast<std::streamsize>(cdSize))) throw Fail("cannot read ZIP central directory");

  std::vector<ZipEntry> images;
  const auto* cb = reinterpret_cast<const uint8_t*>(cd.data());
  size_t pos = 0;
  for (uint16_t i = 0; i < entriesCount; ++i) {
    if (pos + 46 > cd.size() || le32(cb + pos) != 0x02014B50) throw Fail("corrupt ZIP directory entry");
    uint16_t flags = le16(cb + pos + 8);
    uint16_t method = le16(cb + pos + 10);
    uint32_t compSize = le32(cb + pos + 20);
    uint32_t uncompSize = le32(cb + pos + 24);
    uint16_t nameLen = le16(cb + pos + 28);
    uint16_t extraLen = le16(cb + pos + 30);
    uint16_t commentLen = le16(cb + pos + 32);
    uint32_t localOff = le32(cb + pos + 42);
    pos += 46;
    if (pos + nameLen + extraLen + commentLen > cd.size()) throw Fail("truncated ZIP directory entry");
    std::string name(cd.data() + pos, nameLen);
    pos += nameLen + extraLen + commentLen;

    if (lowerAscii(name) == "meta-inf/container.xml") {
      if (isEpub) *isEpub = true;
      return {};
    }

    detail::ImageKind kind{};
    if (isIgnoredZipPath(name) || !imageKindFromExt(name, kind)) continue;
    if (flags & 1) throw Fail("encrypted CBZ archives are not supported");
    if (method != 0 && method != 8) continue;
    if (compSize > kMaxEntryBytes || uncompSize > kMaxEntryBytes) throw Fail("image entry exceeds size limit");
    if (uint64_t(localOff) + 30 > fileSize) throw Fail("corrupt ZIP entry offset");
    images.push_back({std::move(name), method, compSize, uncompSize, localOff, kind});
  }

  std::sort(images.begin(), images.end(), [](const ZipEntry& a, const ZipEntry& b) {
    return naturalLess(a.name, b.name);
  });
  return images;
}

std::string readEntryData(std::ifstream& in, uint64_t fileSize, const ZipEntry& e) {
  uint8_t lhdr[30];
  in.seekg(static_cast<std::streamoff>(e.localHeaderOff));
  if (!in.read(reinterpret_cast<char*>(lhdr), sizeof lhdr) || le32(lhdr) != 0x04034B50)
    throw Fail("corrupt ZIP local header for " + e.name);
  uint16_t nameLen = le16(lhdr + 26);
  uint16_t extraLen = le16(lhdr + 28);
  uint64_t dataOff = e.localHeaderOff + 30 + nameLen + extraLen;
  if (dataOff + e.compSize > fileSize) throw Fail("truncated ZIP entry " + e.name);

  std::string comp(e.compSize, '\0');
  in.seekg(static_cast<std::streamoff>(dataOff));
  if (e.compSize > 0 && !in.read(comp.data(), static_cast<std::streamsize>(e.compSize)))
    throw Fail("cannot read ZIP entry " + e.name);

  if (e.method == 0) {
    if (comp.size() > kMaxEntryBytes) throw Fail("image entry exceeds size limit");
    return comp;
  }

  // Deflate (raw, no zlib wrapper).
  std::string out;
  out.resize(std::min<size_t>(e.uncompSize > 0 ? e.uncompSize : comp.size() * 2, kMaxEntryBytes));
  z_stream zs{};
  zs.next_in = reinterpret_cast<Bytef*>(comp.data());
  zs.avail_in = static_cast<uInt>(comp.size());
  if (inflateInit2(&zs, -MAX_WBITS) != Z_OK) throw Fail("zlib inflate init failed");

  int rc = Z_OK;
  while (rc != Z_STREAM_END) {
    if (zs.total_out >= out.size()) {
      if (out.size() >= kMaxEntryBytes) {
        inflateEnd(&zs);
        throw Fail("image entry exceeds size limit");
      }
      out.resize(std::min<size_t>(out.size() * 2, kMaxEntryBytes));
    }
    zs.next_out = reinterpret_cast<Bytef*>(out.data() + zs.total_out);
    zs.avail_out = static_cast<uInt>(out.size() - zs.total_out);
    rc = inflate(&zs, Z_NO_FLUSH);
    if (rc != Z_OK && rc != Z_STREAM_END) {
      inflateEnd(&zs);
      throw Fail("cannot decompress ZIP entry " + e.name);
    }
  }
  out.resize(static_cast<size_t>(zs.total_out));
  inflateEnd(&zs);
  return out;
}

std::string padIndex(size_t n) {
  char buf[24];
  std::snprintf(buf, sizeof buf, "%04zu", n);
  return buf;
}

std::string buildPageXhtml(const std::string& imgHref, const std::string& title) {
  std::ostringstream o;
  o << "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
    << "<!DOCTYPE html>\n"
    << "<html xmlns=\"http://www.w3.org/1999/xhtml\"><head><title>" << detail::xmlEscape(title) << "</title>"
    << "<style>html, body { margin: 0; padding: 0; text-align: center; } "
    << "img { display: block; margin: 0 auto; max-width: 100%; max-height: 100%; }</style></head>"
    << "<body><img src=\"" << detail::xmlEscape(imgHref) << "\" alt=\"" << detail::xmlEscape(title) << "\"/></body></html>\n";
  return o.str();
}

std::string buildOpf(const std::string& title, const std::string& uid, const std::vector<ZipEntry>& entries) {
  std::ostringstream o;
  o << "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
    << "<package xmlns=\"http://www.idpf.org/2007/opf\" version=\"2.0\" unique-identifier=\"uid\">\n"
    << "<metadata xmlns:dc=\"http://purl.org/dc/elements/1.1/\" xmlns:opf=\"http://www.idpf.org/2007/opf\">\n"
    << "<dc:title>" << detail::xmlEscape(title) << "</dc:title>\n"
    << "<dc:language>en</dc:language>\n"
    << "<dc:identifier id=\"uid\">" << detail::xmlEscape(uid) << "</dc:identifier>\n";
  if (!entries.empty()) o << "<meta name=\"cover\" content=\"cover-image\"/>\n";
  o << "</metadata>\n<manifest>\n"
    << "<item id=\"ncx\" href=\"toc.ncx\" media-type=\"application/x-dtbncx+xml\"/>\n";
  for (size_t i = 0; i < entries.size(); ++i) {
    std::string id = padIndex(i);
    o << "<item id=\"p" << id << "\" href=\"p" << id << ".xhtml\" media-type=\"application/xhtml+xml\"/>\n";
    o << "<item id=\"" << (i == 0 ? std::string("cover-image") : "i" + id) << "\" href=\"images/" << id << "."
      << entries[i].kind.ext << "\" media-type=\"" << entries[i].kind.mime << "\"/>\n";
  }
  o << "</manifest>\n<spine toc=\"ncx\">\n";
  for (size_t i = 0; i < entries.size(); ++i)
    o << "<itemref idref=\"p" << padIndex(i) << "\"/>\n";
  o << "</spine>\n</package>\n";
  return o.str();
}

std::string buildNcx(const std::string& title, const std::string& uid) {
  std::ostringstream o;
  o << "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
    << "<ncx xmlns=\"http://www.daisy.org/z3986/2005/ncx/\" version=\"2005-1\">\n"
    << "<head><meta name=\"dtb:uid\" content=\"" << detail::xmlEscape(uid) << "\"/></head>\n"
    << "<docTitle><text>" << detail::xmlEscape(title) << "</text></docTitle>\n"
    << "<navMap><navPoint id=\"n1\" playOrder=\"1\"><navLabel><text>" << detail::xmlEscape(title)
    << "</text></navLabel><content src=\"p0000.xhtml\"/></navPoint></navMap>\n"
    << "</ncx>\n";
  return o.str();
}

void writeCbzEpub(const std::string& srcPath, const std::string& dstEpub) {
  std::ifstream in(srcPath, std::ios::binary | std::ios::ate);
  if (!in) throw Fail("cannot open CBZ file");
  auto endPos = in.tellg();
  if (endPos < 0) throw Fail("cannot determine CBZ file size");
  uint64_t fileSize = static_cast<uint64_t>(endPos);

  std::vector<ZipEntry> entries = listImageEntries(in, fileSize);
  if (entries.empty()) throw Fail("CBZ archive contains no supported images");

  std::string title = std::filesystem::path(srcPath).stem().string();
  if (title.empty()) title = "Comic";
  std::string uid = "cbz-" + std::to_string(detail::fnv1a(srcPath));

  // Stream directly to a temporary file so large CBZ archives do not double memory usage.
  std::string part = detail::tempPartPath(dstEpub);
  std::error_code ec;
  try {
    std::ofstream out(part, std::ios::binary | std::ios::trunc);
    if (!out) throw Fail("cannot write " + dstEpub);

    detail::ZipWriter z(out);
    z.add("mimetype", "application/epub+zip");
    z.add("META-INF/container.xml",
          "<?xml version=\"1.0\"?>\n<container version=\"1.0\" xmlns=\"urn:oasis:names:tc:opendocument:xmlns:container\">"
          "<rootfiles><rootfile full-path=\"OEBPS/content.opf\" media-type=\"application/oebps-package+xml\"/></rootfiles></container>\n");

    // Sniff each image's magic bytes before writing so misnamed files still get the right MIME type.
    for (size_t i = 0; i < entries.size(); ++i) {
      std::string data = readEntryData(in, fileSize, entries[i]);
      detail::ImageKind detected{};
      if (detail::detectImageKind(data, detected)) entries[i].kind = detected;
      std::string id = padIndex(i);
      std::string relImg = "images/" + id + "." + entries[i].kind.ext;
      z.add("OEBPS/" + relImg, data);
      z.add("OEBPS/p" + id + ".xhtml", buildPageXhtml(relImg, "Page " + std::to_string(i + 1)));
    }
    z.add("OEBPS/content.opf", buildOpf(title, uid, entries));
    z.add("OEBPS/toc.ncx", buildNcx(title, uid));
    if (!z.finish()) throw Fail("cannot finalize " + dstEpub);
  } catch (...) {
    std::filesystem::remove(part, ec);
    throw;
  }
  std::filesystem::rename(part, dstEpub, ec);
  if (ec) {
    std::filesystem::remove(part, ec);
    throw Fail("cannot rename cache file " + dstEpub);
  }
}

}  // namespace

bool cbzToEpub(const std::string& srcPath, const std::string& dstEpub, std::string* error) {
  try {
    writeCbzEpub(srcPath, dstEpub);
    return true;
  } catch (const std::exception& e) {
    if (error) *error = e.what();
    return false;
  }
}

std::string cbzResolve(const std::string& srcPath) {
  if (!hasZipMagic(srcPath)) return srcPath;
  try {
    // Check archive contents rather than filename so library copies (<hash>.epub) are also recognized.
    std::ifstream in(srcPath, std::ios::binary | std::ios::ate);
    if (!in) return srcPath;
    auto endPos = in.tellg();
    if (endPos < 22) return srcPath;
    bool isEpub = false;
    auto entries = listImageEntries(in, static_cast<uint64_t>(endPos), &isEpub);
    if (isEpub || entries.empty()) return srcPath;
    in.close();

    uint64_t hash = 0, size = 0;
    if (!detail::hashFile(srcPath, hash, size)) return srcPath;
    std::filesystem::path dir = detail::resolveCacheDir("cbz");
    if (dir.empty()) return srcPath;
    char name[48];
    std::snprintf(name, sizeof name, "%016llx-%llu-v%d.epub",
                  static_cast<unsigned long long>(hash), static_cast<unsigned long long>(size), kConverterVersion);
    std::filesystem::path dst = dir / name;
    std::error_code ec;
    if (std::filesystem::exists(dst, ec)) return dst.string();
    std::filesystem::create_directories(dir, ec);
    if (ec) return srcPath;
    writeCbzEpub(srcPath, dst.string());
    return dst.string();
  } catch (const std::exception& e) {
    std::fprintf(stderr, "cbz: %s: %s\n", srcPath.c_str(), e.what());
    return srcPath;
  }
}

}  // namespace er
