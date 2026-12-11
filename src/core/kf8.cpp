// SPDX-License-Identifier: GPL-3.0-or-later
#include "kf8.h"

#include <zlib.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <stdexcept>
#include <vector>

#include <unistd.h>

namespace er {
namespace {

constexpr int kConverterVersion = 1;  // bump to invalidate cached conversions

struct Fail : std::runtime_error {
  using std::runtime_error::runtime_error;
};

// ---------------------------------------------------------------- byte access
uint32_t be32(const std::string& s, size_t o) {
  if (o + 4 > s.size()) throw Fail("truncated file");
  auto p = reinterpret_cast<const uint8_t*>(s.data()) + o;
  return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | p[3];
}
uint32_t be16(const std::string& s, size_t o) {
  if (o + 2 > s.size()) throw Fail("truncated file");
  auto p = reinterpret_cast<const uint8_t*>(s.data()) + o;
  return (uint32_t(p[0]) << 8) | p[1];
}

// MOBI forward variable-width integer: 7 bits per byte, the last byte has the high bit set.
uint32_t vwi(const std::string& s, size_t& pos, size_t end) {
  uint32_t v = 0;
  for (int i = 0; i < 5; ++i) {
    if (pos >= end || pos >= s.size()) throw Fail("truncated index entry");
    uint8_t b = uint8_t(s[pos++]);
    v = (v << 7) | (b & 0x7F);
    if (b & 0x80) return v;
  }
  throw Fail("bad variable-width integer");
}

// ---------------------------------------------------------------- PalmDB container
struct Pdb {
  std::string d;
  std::vector<uint32_t> off;  // one per record, plus the end of the file

  void parse() {
    if (d.size() < 78 + 8 || d.compare(60, 8, "BOOKMOBI") != 0) throw Fail("not a Kindle/MOBI file");
    size_t n = be16(d, 76);
    if (n < 2 || 78 + 8 * n > d.size()) throw Fail("bad record list");
    for (size_t i = 0; i < n; ++i) off.push_back(be32(d, 78 + 8 * i));
    off.push_back(uint32_t(d.size()));
    for (size_t i = 0; i < n; ++i)
      if (off[i] > off[i + 1] || off[i + 1] > d.size()) throw Fail("bad record offsets");
  }
  size_t count() const { return off.size() - 1; }
  std::string rec(size_t i) const {
    if (i >= count()) throw Fail("record out of range");
    return d.substr(off[i], off[i + 1] - off[i]);
  }
};

// ---------------------------------------------------------------- MOBI header
struct Header {
  size_t base = 0;  // first record of the KF8 part (0 for a KF8-only file)
  uint32_t compression = 0, textLen = 0, textRecs = 0, extraFlags = 0, codepage = 0;
  uint32_t firstImage = 0xFFFFFFFF, fdst = 0xFFFFFFFF, ncx = 0xFFFFFFFF, frag = 0xFFFFFFFF, skel = 0xFFFFFFFF;
  std::string fullName;
  std::multimap<uint32_t, std::string> exth;

  std::string first(uint32_t tag) const {
    auto it = exth.find(tag);
    return it == exth.end() ? std::string() : it->second;
  }
};

bool parseExth(const std::string& r0, size_t at, std::multimap<uint32_t, std::string>& out) {
  if (at + 12 > r0.size() || r0.compare(at, 4, "EXTH") != 0) return false;
  uint32_t cnt = be32(r0, at + 8);
  size_t p = at + 12;
  for (uint32_t i = 0; i < cnt; ++i) {
    if (p + 8 > r0.size()) break;
    uint32_t tag = be32(r0, p), len = be32(r0, p + 4);
    if (len < 8 || p + len > r0.size()) break;
    out.emplace(tag, r0.substr(p + 8, len - 8));
    p += len;
  }
  return true;
}

Header readHeader(const Pdb& pdb, size_t base) {
  std::string r0 = pdb.rec(base);
  if (r0.size() < 132 || r0.compare(16, 4, "MOBI") != 0) throw Fail("no MOBI header");
  Header h;
  h.base = base;
  h.compression = be16(r0, 0);
  h.textLen = be32(r0, 4);
  h.textRecs = be16(r0, 8);
  if (be16(r0, 12) != 0) throw Fail("this book is DRM-protected");
  uint32_t hlen = be32(r0, 20);
  h.codepage = be32(r0, 28);
  uint32_t version = be32(r0, 36);
  if (version != 8) throw Fail("not a KF8 header");
  if (hlen >= 0xB0 + 4 && r0.size() >= 0xAC + 4) {
    uint32_t drm = be32(r0, 168);
    if (drm != 0xFFFFFFFF && drm != 0) throw Fail("this book is DRM-protected");
  }
  h.firstImage = be32(r0, 108);
  uint32_t flags = be32(r0, 128);
  if (hlen >= 0xE4 && r0.size() >= 244) h.extraFlags = be16(r0, 242);
  if (r0.size() >= 0x108) {
    h.fdst = be32(r0, 192);
    h.ncx = be32(r0, 244);
    h.frag = be32(r0, 248);
    h.skel = be32(r0, 252);
  }
  uint32_t no = be32(r0, 84), nl = be32(r0, 88);
  if (no < r0.size() && size_t(no) + nl <= r0.size()) h.fullName = r0.substr(no, nl);
  if (flags & 0x40) parseExth(r0, size_t(16) + hlen, h.exth);
  return h;
}

// Only KF8-only files (the usual AZW3) are handled: the KF8 header is in record 0. Hybrid MOBI/AZW files,
// which hold a MOBI 6 book followed by a KF8 part, already read well through crengine's MOBI 6 path.
Header locate(const Pdb& pdb) {
  std::string r0 = pdb.rec(0);
  if (r0.size() < 132 || r0.compare(16, 4, "MOBI") != 0 || be32(r0, 36) != 8) throw Fail("not a KF8-only book");
  return readHeader(pdb, 0);
}

// ---------------------------------------------------------------- text
std::string palmdoc(const std::string& in) {
  std::string out;
  size_t i = 0, n = in.size();
  while (i < n) {
    unsigned c = uint8_t(in[i++]);
    if (c == 0 || (c >= 9 && c <= 0x7F)) {
      out.push_back(char(c));
    } else if (c <= 8) {
      if (i + c > n) throw Fail("bad PalmDOC data");
      out.append(in, i, c);
      i += c;
    } else if (c >= 0xC0) {
      out.push_back(' ');
      out.push_back(char(c ^ 0x80));
    } else {
      if (i >= n) break;
      unsigned v = ((c << 8) | uint8_t(in[i++])) & 0x3FFF;
      size_t len = (v & 7) + 3, dist = v >> 3;
      if (dist == 0 || dist > out.size()) throw Fail("bad PalmDOC data");
      for (size_t k = 0; k < len; ++k) out.push_back(out[out.size() - dist]);
    }
  }
  return out;
}

size_t trailingEntry(const std::string& r, size_t size) {
  size_t bit = 0, result = 0;
  while (size > 0) {
    uint8_t v = uint8_t(r[size - 1]);
    result |= size_t(v & 0x7F) << bit;
    bit += 7;
    --size;
    if ((v & 0x80) || bit >= 28 || size == 0) break;
  }
  return result;
}

size_t trailingSize(const std::string& r, uint32_t flags) {
  size_t num = 0;
  for (uint32_t f = flags >> 1; f; f >>= 1)
    if (f & 1) num += trailingEntry(r, r.size() - std::min(num, r.size()));
  if (flags & 1) {
    if (num >= r.size()) return r.size();
    num += (uint8_t(r[r.size() - num - 1]) & 3) + 1;
  }
  return std::min(num, r.size());
}

std::string rawText(const Pdb& pdb, const Header& h) {
  if (h.compression != 1 && h.compression != 2) throw Fail("unsupported text compression");
  if (h.codepage != 65001) throw Fail("unsupported text encoding");
  std::string text;
  for (uint32_t i = 1; i <= h.textRecs; ++i) {
    std::string r = pdb.rec(h.base + i);
    r.resize(r.size() - trailingSize(r, h.extraFlags));
    text += h.compression == 2 ? palmdoc(r) : r;
  }
  if (text.size() > h.textLen) text.resize(h.textLen);
  return text;
}

// ---------------------------------------------------------------- INDX indexes
struct Entry {
  std::string label;
  std::map<int, std::vector<uint32_t>> tags;
  uint32_t one(int tag, uint32_t dflt = 0) const {
    auto it = tags.find(tag);
    return it == tags.end() || it->second.empty() ? dflt : it->second[0];
  }
};

struct Index {
  std::vector<Entry> entries;
  std::map<uint32_t, std::string> cncx;
  std::string str(uint32_t off) const {
    auto it = cncx.find(off);
    return it == cncx.end() ? std::string() : it->second;
  }
};

Index readIndex(const Pdb& pdb, size_t base, uint32_t idx) {
  Index out;
  if (idx == 0xFFFFFFFF) return out;
  std::string hd = pdb.rec(base + idx);
  if (hd.size() < 56 || hd.compare(0, 4, "INDX") != 0) throw Fail("bad index record");
  uint32_t nData = be32(hd, 24), nCncx = be32(hd, 52);
  size_t tagx = hd.find("TAGX", 4);
  if (tagx == std::string::npos) throw Fail("index has no TAGX table");
  uint32_t tagxLen = be32(hd, tagx + 4), cbCount = be32(hd, tagx + 8);
  struct Tag { int tag, vpe, mask, end; };
  std::vector<Tag> defs;
  for (size_t p = tagx + 12; p + 4 <= tagx + tagxLen && p + 4 <= hd.size(); p += 4)
    defs.push_back({uint8_t(hd[p]), uint8_t(hd[p + 1]), uint8_t(hd[p + 2]), uint8_t(hd[p + 3])});

  for (uint32_t c = 0; c < nCncx; ++c) {
    std::string r = pdb.rec(base + idx + 1 + nData + c);
    size_t pos = 0;
    while (pos < r.size()) {
      size_t at = pos;
      uint32_t len;
      try {
        len = vwi(r, pos, r.size());
      } catch (const Fail&) {
        break;  // zero padding at the end of the record
      }
      if (pos + len > r.size()) break;
      if (size_t(c) * 0x10000 + at > UINT32_MAX) throw Fail("CNCX offset overflow");
      out.cncx[uint32_t(size_t(c) * 0x10000 + at)] = r.substr(pos, len);
      pos += len;
    }
  }

  for (uint32_t i = 1; i <= nData; ++i) {
    std::string r = pdb.rec(base + idx + i);
    if (r.size() < 32 || r.compare(0, 4, "INDX") != 0) throw Fail("bad index data record");
    uint32_t idxt = be32(r, 20), n = be32(r, 24);
    if (idxt + 4 + 2 * size_t(n) > r.size() || r.compare(idxt, 4, "IDXT") != 0) throw Fail("bad index table");
    std::vector<size_t> offs;
    for (uint32_t k = 0; k < n; ++k) offs.push_back(be16(r, idxt + 4 + 2 * k));
    offs.push_back(idxt);
    for (uint32_t k = 0; k < n; ++k) {
      size_t p = offs[k], end = offs[k + 1];
      if (p >= end || end > r.size()) throw Fail("bad index entry");
      Entry e;
      size_t ll = uint8_t(r[p++]);
      if (p + ll + cbCount > end) throw Fail("bad index entry");
      e.label = r.substr(p, ll);
      p += ll;
      std::string cb = r.substr(p, cbCount);
      p += cbCount;
      struct Want { int tag; uint32_t count; int64_t bytes; int vpe; };
      std::vector<Want> want;
      size_t cbi = 0;
      for (const Tag& t : defs) {
        if (t.end & 1) { ++cbi; continue; }
        if (cbi >= cb.size()) break;
        uint32_t mask = uint32_t(t.mask), val = uint8_t(cb[cbi]) & mask;
        if (!val) continue;
        if (val == mask) {
          if (mask & (mask - 1)) want.push_back({t.tag, 0, int64_t(vwi(r, p, end)), t.vpe});
          else want.push_back({t.tag, 1, -1, t.vpe});
        } else {
          while (!(mask & 1)) { mask >>= 1; val >>= 1; }
          want.push_back({t.tag, val, -1, t.vpe});
        }
      }
      for (const Want& w : want) {
        std::vector<uint32_t>& v = e.tags[w.tag];
        if (w.bytes >= 0) {
          size_t stop = p + size_t(w.bytes);
          while (p < stop) v.push_back(vwi(r, p, end));
        } else {
          for (uint32_t j = 0; j < w.count * uint32_t(w.vpe); ++j) v.push_back(vwi(r, p, end));
        }
      }
      out.entries.push_back(std::move(e));
    }
  }
  return out;
}

// ---------------------------------------------------------------- helpers
// Kindle's base-32 numbers: digits 0-9 then A-V.
uint32_t b32(const std::string& s) {
  uint32_t v = 0;
  for (char c : s) {
    int d = c >= '0' && c <= '9' ? c - '0' : c >= 'A' && c <= 'V' ? c - 'A' + 10 : c >= 'a' && c <= 'v' ? c - 'a' + 10 : -1;
    if (d < 0) throw Fail("bad kindle: number");
    v = v * 32 + uint32_t(d);
  }
  return v;
}

std::string xmlEscape(const std::string& s) {
  std::string o;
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

std::string pad(unsigned n, int w) {
  char b[32];
  std::snprintf(b, sizeof b, "%0*u", w, n);
  return b;
}

struct ImageKind { const char* ext; const char* mime; };
bool imageKind(const std::string& r, ImageKind& k) {
  if (r.size() > 3 && uint8_t(r[0]) == 0xFF && uint8_t(r[1]) == 0xD8) { k = {"jpg", "image/jpeg"}; return true; }
  if (r.compare(0, 4, "\x89PNG") == 0) { k = {"png", "image/png"}; return true; }
  if (r.compare(0, 4, "GIF8") == 0) { k = {"gif", "image/gif"}; return true; }
  if (r.compare(0, 2, "BM") == 0 && r.size() > 14) { k = {"bmp", "image/bmp"}; return true; }
  return false;
}

// ---------------------------------------------------------------- zip (stored) writer
struct ZipOut {
  std::string buf;
  struct Rec { std::string name; uint32_t crc, size, off; };
  std::vector<Rec> recs;
  static void le16(std::string& s, uint32_t v) { s.push_back(char(v)); s.push_back(char(v >> 8)); }
  static void le32(std::string& s, uint32_t v) { le16(s, v & 0xFFFF); le16(s, v >> 16); }
  void add(const std::string& name, const std::string& data) {
    uint32_t crc = uint32_t(crc32(0, reinterpret_cast<const Bytef*>(data.data()), uInt(data.size())));
    recs.push_back({name, crc, uint32_t(data.size()), uint32_t(buf.size())});
    le32(buf, 0x04034B50);
    le16(buf, 20); le16(buf, 0x0800); le16(buf, 0); le16(buf, 0); le16(buf, 0x21);
    le32(buf, crc); le32(buf, uint32_t(data.size())); le32(buf, uint32_t(data.size()));
    le16(buf, uint32_t(name.size())); le16(buf, 0);
    buf += name;
    buf += data;
  }
  std::string finish() {
    uint32_t cdOff = uint32_t(buf.size());
    for (const Rec& r : recs) {
      le32(buf, 0x02014B50);
      le16(buf, 20); le16(buf, 20); le16(buf, 0x0800); le16(buf, 0); le16(buf, 0); le16(buf, 0x21);
      le32(buf, r.crc); le32(buf, r.size); le32(buf, r.size);
      le16(buf, uint32_t(r.name.size())); le16(buf, 0); le16(buf, 0); le16(buf, 0); le16(buf, 0);
      le32(buf, 0); le32(buf, r.off);
      buf += r.name;
    }
    uint32_t cdSize = uint32_t(buf.size()) - cdOff;
    le32(buf, 0x06054B50);
    le16(buf, 0); le16(buf, 0); le16(buf, uint32_t(recs.size())); le16(buf, uint32_t(recs.size()));
    le32(buf, cdSize); le32(buf, cdOff); le16(buf, 0);
    return buf;
  }
};

// ---------------------------------------------------------------- the converter
struct Converter {
  const Pdb& pdb;
  Header h;
  std::vector<std::string> flows;  // flow 0 is the skeleton/chunk text, the rest are CSS and SVG
  struct Skel { uint32_t pos, len, chunks; };
  struct Chunk { uint32_t insertPos, file, start, length; };
  std::vector<std::string> files;  // reassembled XHTML, in reading order
  struct Loc { size_t file; size_t off; };
  std::vector<Loc> chunkLoc;       // where each chunk's text begins in its file (original coordinates)
  Index ncxIdx;

  // Resources the rewritten text refers to.
  std::map<uint32_t, std::pair<std::string, ImageKind>> images;  // embed number -> (zip path, kind)
  std::map<uint32_t, std::string> imageData;
  // Link targets: kindle:pos string -> "partNNNN.xhtml#id".
  std::map<std::string, std::string> posTarget;
  struct Need { size_t file, tagStart; };
  std::map<std::pair<size_t, size_t>, std::string> anchorId;  // (file, tag start) -> id
  std::map<size_t, std::vector<std::pair<size_t, std::string>>> inject;  // file -> (insert at, text)

  explicit Converter(const Pdb& p) : pdb(p), h(locate(p)) {}

  static std::string fileName(size_t i) { return "part" + pad(unsigned(i), 4) + ".xhtml"; }
  std::string flowName(uint32_t i) const {
    const std::string& f = flows.at(i);
    size_t k = f.find_first_not_of(" \t\r\n");
    bool svg = k != std::string::npos && (f.compare(k, 4, "<svg") == 0 || f.compare(k, 5, "<?xml") == 0);
    return "flow" + pad(i, 4) + (svg ? ".svg" : ".css");
  }

  void splitFlows(const std::string& text) {
    std::vector<std::pair<uint32_t, uint32_t>> ranges;
    if (h.fdst != 0xFFFFFFFF) {
      std::string r = pdb.rec(h.base + h.fdst);
      if (r.compare(0, 4, "FDST") != 0) throw Fail("bad flow table");
      uint32_t off = be32(r, 4), n = be32(r, 8);
      if (off > r.size() || size_t(n) > (r.size() - off) / 8) throw Fail("bad flow table");
      for (uint32_t i = 0; i < n; ++i) {
        size_t entry = size_t(off) + size_t(i) * 8;
        ranges.push_back({be32(r, entry), be32(r, entry + 4)});
      }
    }
    if (ranges.empty()) ranges.push_back({0, uint32_t(text.size())});
    for (auto& rg : ranges) {
      if (rg.first > rg.second || rg.second > text.size()) throw Fail("bad flow range");
      flows.push_back(text.substr(rg.first, rg.second - rg.first));
    }
  }

  void assemble() {
    Index skelIdx = readIndex(pdb, h.base, h.skel);
    Index fragIdx = readIndex(pdb, h.base, h.frag);
    if (skelIdx.entries.empty() || fragIdx.entries.empty()) throw Fail("no skeleton index");
    std::vector<Skel> skels;
    for (const Entry& e : skelIdx.entries) {
      auto it = e.tags.find(6);
      if (it == e.tags.end() || it->second.size() < 2) throw Fail("bad skeleton entry");
      skels.push_back({it->second[0], it->second[1], e.one(1)});
    }
    std::vector<Chunk> chunks;
    for (const Entry& e : fragIdx.entries) {
      auto it = e.tags.find(6);
      if (it == e.tags.end() || it->second.size() < 2) throw Fail("bad chunk entry");
      chunks.push_back({uint32_t(std::strtoul(e.label.c_str(), nullptr, 10)), e.one(3), it->second[0], it->second[1]});
    }
    const std::string& text = flows[0];
    size_t ci = 0;
    for (size_t s = 0; s < skels.size(); ++s) {
      const Skel& sk = skels[s];
      if (size_t(sk.pos) + sk.len > text.size()) throw Fail("skeleton outside the text");
      size_t base = size_t(sk.pos) + sk.len;
      std::string out = text.substr(sk.pos, sk.len);
      for (uint32_t j = 0; j < sk.chunks; ++j, ++ci) {
        if (ci >= chunks.size()) throw Fail("chunk index too short");
        const Chunk& c = chunks[ci];
        if (base + c.length > text.size() || c.insertPos < sk.pos) throw Fail("chunk outside the text");
        size_t ip = c.insertPos - sk.pos;
        if (ip > out.size()) throw Fail("chunk insert position outside its file");
        out.insert(ip, text, base, c.length);
        chunkLoc.push_back({s, ip});
        base += c.length;
      }
      files.push_back(std::move(out));
    }
  }

  // The tag a position falls in, or the next tag starting after it. Sets [start, nameEnd, end).
  bool tagAt(const std::string& t, size_t pos, size_t& start, size_t& nameEnd, size_t& end) const {
    if (pos > t.size()) return false;
    size_t lt = t.rfind('<', pos == 0 ? 0 : pos - (pos < t.size() && t[pos] == '<' ? 0 : 1));
    size_t gt = lt == std::string::npos ? std::string::npos : t.find('>', lt);
    if (lt != std::string::npos && gt != std::string::npos && gt >= pos && pos > lt) {
      // inside a tag
    } else {
      lt = pos;
      while (true) {
        lt = t.find('<', lt);
        if (lt == std::string::npos) return false;
        if (lt + 1 < t.size() && (isalpha(uint8_t(t[lt + 1])))) break;
        ++lt;
      }
    }
    if (lt + 1 >= t.size() || !isalpha(uint8_t(t[lt + 1]))) return false;
    gt = t.find('>', lt);
    if (gt == std::string::npos) return false;
    size_t ne = lt + 1;
    while (ne < gt && !isspace(uint8_t(t[ne])) && t[ne] != '/' && t[ne] != '>') ++ne;
    start = lt; nameEnd = ne; end = gt + 1;
    return true;
  }

  // Resolves a kindle:pos link to a (file, id), planning an id attribute where the tag has none.
  std::string resolvePos(uint32_t fid, uint32_t off) {
    if (fid >= chunkLoc.size()) return std::string();
    const Loc& l = chunkLoc[fid];
    const std::string& t = files[l.file];
    size_t pos = l.off + off, ts, ne, te;
    if (!tagAt(t, pos, ts, ne, te)) return fileName(l.file);
    auto key = std::make_pair(l.file, ts);
    auto it = anchorId.find(key);
    if (it == anchorId.end()) {
      std::string tag = t.substr(ts, te - ts), id;
      size_t p = 0;
      while ((p = tag.find("id=\"", p)) != std::string::npos) {
        if (p > 0 && isspace(uint8_t(tag[p - 1]))) {
          size_t q = tag.find('"', p + 4);
          if (q != std::string::npos) id = tag.substr(p + 4, q - p - 4);
          break;
        }
        p += 4;
      }
      if (id.empty()) {
        id = "kf8-" + std::to_string(l.file) + "-" + std::to_string(ts);
        inject[l.file].push_back({ne, " id=\"" + id + "\""});
      }
      it = anchorId.emplace(key, id).first;
    }
    return fileName(l.file) + "#" + it->second;
  }

  // Walks s, handing each kindle: reference to fn(kind, token, args) -> replacement.
  template <class F>
  std::string rewrite(const std::string& s, F fn) {
    std::string out;
    size_t i = 0;
    while (true) {
      size_t k = s.find("kindle:", i);
      if (k == std::string::npos) break;
      out.append(s, i, k - i);
      size_t e = k;
      std::string rep;
      bool done = false;
      if (s.compare(k, 15, "kindle:pos:fid:") == 0 && s.size() >= k + 15 + 4 + 5 + 10 && s.compare(k + 19, 5, ":off:") == 0) {
        e = k + 15 + 4 + 5 + 10;
        rep = fn(0, s.substr(k, e - k), s.substr(k + 15, 4), s.substr(k + 24, 10));
        done = true;
      } else if (s.compare(k, 13, "kindle:embed:") == 0 && s.size() >= k + 17) {
        e = k + 17;
        std::string num = s.substr(k + 13, 4);
        if (s.compare(e, 6, "?mime=") == 0) {
          e += 6;
          while (e < s.size() && !strchr("\"')< \t\r\n", s[e])) ++e;
        }
        rep = fn(1, s.substr(k, e - k), num, "");
        done = true;
      } else if (s.compare(k, 12, "kindle:flow:") == 0 && s.size() >= k + 16) {
        e = k + 16;
        std::string num = s.substr(k + 12, 4);
        if (s.compare(e, 6, "?mime=") == 0) {
          e += 6;
          while (e < s.size() && !strchr("\"')< \t\r\n", s[e])) ++e;
        }
        rep = fn(2, s.substr(k, e - k), num, "");
        done = true;
      }
      if (!done) { out += "kindle:"; i = k + 7; continue; }
      out += rep;
      i = e;
    }
    out.append(s, i, std::string::npos);
    return out;
  }

  std::string imagePath(uint32_t n1) {  // n1: 1-based embed number
    auto it = images.find(n1);
    if (it != images.end()) return it->second.first;
    if (n1 == 0 || h.firstImage == 0xFFFFFFFF) return std::string();
    size_t rec = h.base + h.firstImage + (n1 - 1);
    if (rec >= pdb.count()) return std::string();
    std::string r = pdb.rec(rec);
    ImageKind k;
    if (!imageKind(r, k)) return std::string();
    std::string path = "images/img" + pad(n1, 5) + "." + k.ext;
    images[n1] = {path, k};
    imageData[n1] = std::move(r);
    return path;
  }

  std::string fixResources(const std::string& s, bool collectOnly) {
    return rewrite(s, [&](int kind, const std::string& tok, const std::string& a, const std::string& b) -> std::string {
      try {
        if (kind == 0) {
          if (collectOnly) {
            if (!posTarget.count(tok)) posTarget[tok] = resolvePos(b32(a), b32(b));
            return tok;
          }
          auto it = posTarget.find(tok);
          return it != posTarget.end() && !it->second.empty() ? it->second : tok;
        }
        if (kind == 1) {
          std::string p = imagePath(b32(a));
          return p.empty() ? tok : p;
        }
        uint32_t f = b32(a);
        return f > 0 && f < flows.size() ? flowName(f) : tok;
      } catch (const Fail&) {
        return tok;
      }
    });
  }

  void applyInjections() {
    for (auto& kv : inject) {
      auto& v = kv.second;
      std::sort(v.begin(), v.end(), [](auto& x, auto& y) { return x.first > y.first; });
      for (auto& in : v) files[kv.first].insert(in.first, in.second);
    }
  }

  struct Toc { std::string label, target; int depth; };
  std::vector<Toc> readToc() {
    std::vector<Toc> toc;
    try {
      ncxIdx = readIndex(pdb, h.base, h.ncx);
    } catch (const Fail&) {
      return toc;
    }
    for (const Entry& e : ncxIdx.entries) {
      auto it = e.tags.find(6);
      if (it == e.tags.end() || it->second.size() < 2) continue;
      std::string label = ncxIdx.str(e.one(3, 0xFFFFFFFF));
      if (label.empty()) continue;
      std::string tgt = resolvePos(it->second[0], it->second[1]);
      if (tgt.empty()) continue;
      toc.push_back({label, tgt, int(e.one(4, 0))});
    }
    return toc;
  }

  std::string ncxXml(const std::vector<Toc>& toc, const std::string& title, const std::string& uid) {
    std::ostringstream o;
    o << "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<ncx xmlns=\"http://www.daisy.org/z3986/2005/ncx/\" version=\"2005-1\">\n"
      << "<head><meta name=\"dtb:uid\" content=\"" << xmlEscape(uid) << "\"/></head>\n<docTitle><text>" << xmlEscape(title)
      << "</text></docTitle>\n<navMap>\n";
    int open = 0, n = 0, prev = -1;
    for (size_t i = 0; i < toc.size(); ++i) {
      int d = std::max(0, toc[i].depth);
      if (prev >= 0 && d > prev + 1) d = prev + 1;
      if (prev >= 0) {
        if (d > prev) {
        } else {
          for (int k = prev; k >= d; --k) { o << "</navPoint>\n"; --open; }
        }
      }
      ++n;
      o << "<navPoint id=\"n" << n << "\" playOrder=\"" << n << "\"><navLabel><text>" << xmlEscape(toc[i].label)
        << "</text></navLabel><content src=\"" << xmlEscape(toc[i].target) << "\"/>\n";
      ++open;
      prev = d;
    }
    while (open-- > 0) o << "</navPoint>\n";
    o << "</navMap>\n</ncx>\n";
    return o.str();
  }

  std::string convert() {
    std::string text = rawText(pdb, h);
    splitFlows(text);
    assemble();
    std::vector<Toc> toc = readToc();

    // Plan every link target before touching the text, since inserting ids shifts offsets.
    for (const std::string& f : files) fixResources(f, true);
    for (size_t i = 1; i < flows.size(); ++i) fixResources(flows[i], true);
    applyInjections();
    for (std::string& f : files) f = fixResources(f, false);
    for (size_t i = 1; i < flows.size(); ++i) flows[i] = fixResources(flows[i], false);

    std::string title = h.first(503);
    if (title.empty()) title = h.fullName;
    if (title.empty()) title = "Untitled";
    std::string uid = h.first(113);
    if (uid.empty()) uid = h.first(504);
    if (uid.empty()) uid = "kf8-book";

    std::string coverPath;
    {
      std::string c = h.first(201);
      if (c.size() == 4) coverPath = imagePath(be32(c, 0) + 1);
    }

    std::ostringstream opf;
    opf << "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<package xmlns=\"http://www.idpf.org/2007/opf\" version=\"2.0\" unique-identifier=\"uid\">\n"
        << "<metadata xmlns:dc=\"http://purl.org/dc/elements/1.1/\" xmlns:opf=\"http://www.idpf.org/2007/opf\">\n"
        << "<dc:title>" << xmlEscape(title) << "</dc:title>\n";
    auto range = h.exth.equal_range(100);
    for (auto it = range.first; it != range.second; ++it) opf << "<dc:creator>" << xmlEscape(it->second) << "</dc:creator>\n";
    std::string lang = h.first(524);
    opf << "<dc:language>" << xmlEscape(lang.empty() ? "en" : lang) << "</dc:language>\n"
        << "<dc:identifier id=\"uid\">" << xmlEscape(uid) << "</dc:identifier>\n";
    if (!h.first(101).empty()) opf << "<dc:publisher>" << xmlEscape(h.first(101)) << "</dc:publisher>\n";
    if (!h.first(103).empty()) opf << "<dc:description>" << xmlEscape(h.first(103)) << "</dc:description>\n";
    if (!coverPath.empty()) opf << "<meta name=\"cover\" content=\"cover-image\"/>\n";
    opf << "</metadata>\n<manifest>\n<item id=\"ncx\" href=\"toc.ncx\" media-type=\"application/x-dtbncx+xml\"/>\n";
    for (size_t i = 0; i < files.size(); ++i)
      opf << "<item id=\"p" << i << "\" href=\"" << fileName(i) << "\" media-type=\"application/xhtml+xml\"/>\n";
    for (size_t i = 1; i < flows.size(); ++i) {
      std::string n = flowName(uint32_t(i));
      opf << "<item id=\"f" << i << "\" href=\"" << n << "\" media-type=\"" << (n.back() == 'g' ? "image/svg+xml" : "text/css") << "\"/>\n";
    }
    for (auto& kv : images)
      opf << "<item id=\"" << (kv.second.first == coverPath ? std::string("cover-image") : "i" + std::to_string(kv.first))
          << "\" href=\"" << kv.second.first << "\" media-type=\"" << kv.second.second.mime << "\"/>\n";
    opf << "</manifest>\n<spine toc=\"ncx\">\n";
    for (size_t i = 0; i < files.size(); ++i) opf << "<itemref idref=\"p" << i << "\"/>\n";
    opf << "</spine>\n</package>\n";

    if (toc.empty() && !files.empty()) toc.push_back({title, fileName(0), 0});

    ZipOut z;
    z.add("mimetype", "application/epub+zip");
    z.add("META-INF/container.xml",
          "<?xml version=\"1.0\"?>\n<container version=\"1.0\" xmlns=\"urn:oasis:names:tc:opendocument:xmlns:container\">"
          "<rootfiles><rootfile full-path=\"OEBPS/content.opf\" media-type=\"application/oebps-package+xml\"/></rootfiles></container>\n");
    z.add("OEBPS/content.opf", opf.str());
    z.add("OEBPS/toc.ncx", ncxXml(toc, title, uid));
    for (size_t i = 0; i < files.size(); ++i) z.add("OEBPS/" + fileName(i), files[i]);
    for (size_t i = 1; i < flows.size(); ++i) z.add("OEBPS/" + flowName(uint32_t(i)), flows[i]);
    for (auto& kv : images) z.add("OEBPS/" + kv.second.first, imageData[kv.first]);
    return z.finish();
  }
};

bool readAll(const std::string& path, std::string& out) {
  std::ifstream in(path, std::ios::binary);
  if (!in) return false;
  std::ostringstream ss;
  ss << in.rdbuf();
  out = ss.str();
  return true;
}

uint64_t fnv(const std::string& s, uint64_t h = 1469598103934665603ULL) {
  for (unsigned char c : s) { h ^= c; h *= 1099511628211ULL; }
  return h;
}

std::string convertBytes(const std::string& bytes) {
  Pdb pdb;
  pdb.d = bytes;
  pdb.parse();
  Converter c(pdb);
  return c.convert();
}

}  // namespace

static void writeFileAtomically(const std::string& dst, const std::string& bytes, const std::string& errMsg) {
  static std::atomic<uint64_t> seq{0};
  std::string part = dst + ".part" + std::to_string(::getpid()) + "-" + std::to_string(seq.fetch_add(1, std::memory_order_relaxed));
  std::error_code ec;
  {
    std::ofstream out(part, std::ios::binary | std::ios::trunc);
    out.write(bytes.data(), std::streamsize(bytes.size()));
    out.flush();
    if (!out) {
      std::filesystem::remove(part, ec);
      throw Fail(errMsg);
    }
  }
  std::filesystem::rename(part, dst, ec);
  if (ec) {
    std::filesystem::remove(part, ec);
    throw Fail(errMsg);
  }
}

bool kf8ToEpub(const std::string& srcPath, const std::string& dstEpub, std::string* error) {
  try {
    std::string bytes;
    if (!readAll(srcPath, bytes)) throw Fail("cannot read the file");
    std::string epub = convertBytes(bytes);
    writeFileAtomically(dstEpub, epub, "cannot write " + dstEpub);
    return true;
  } catch (const std::exception& e) {
    if (error) *error = e.what();
    return false;
  }
}

std::string kf8Resolve(const std::string& srcPath) {
  try {
    std::string bytes;
    {
      std::ifstream in(srcPath, std::ios::binary);
      char magic[68];
      if (!in.read(magic, sizeof magic) || std::string(magic + 60, 8) != "BOOKMOBI") return srcPath;
    }
    if (!readAll(srcPath, bytes)) return srcPath;
    Pdb pdb;
    pdb.d = std::move(bytes);
    pdb.parse();
    try {
      locate(pdb);  // not KF8 (a plain MOBI 6 book): leave it to crengine
    } catch (const Fail&) {
      return srcPath;
    }
    const char* xdg = std::getenv("XDG_CACHE_HOME");
    const char* home = std::getenv("HOME");
    std::error_code ec;
    std::filesystem::path dir;
    if (xdg && *xdg) {
      dir = std::filesystem::path(xdg) / "pagewren/kf8";
    } else if (home && *home) {
      dir = std::filesystem::path(home) / ".cache/pagewren/kf8";
    } else {
      auto tmp = std::filesystem::temp_directory_path(ec);
      if (ec) return srcPath;
      dir = tmp / ("pagewren-kf8-" + std::to_string(::getuid()));
    }
    char name[48];
    std::snprintf(name, sizeof name, "%016llx-%zu-v%d.epub", (unsigned long long)fnv(pdb.d, fnv("pagewren")), pdb.d.size(), kConverterVersion);
    std::filesystem::path dst = dir / name;
    if (std::filesystem::exists(dst, ec)) return dst.string();
    std::filesystem::create_directories(dir, ec);
    if (ec) return srcPath;
    std::string epub = [&] {
      Converter c(pdb);
      return c.convert();
    }();
    writeFileAtomically(dst.string(), epub, "cannot write the cache file");
    return dst.string();
  } catch (const std::exception& e) {
    std::fprintf(stderr, "kf8: %s: %s; opening it as an ordinary MOBI\n", srcPath.c_str(), e.what());
    return srcPath;
  }
}

}  // namespace er
