// SPDX-License-Identifier: GPL-3.0-or-later
#include "dict.h"

#include <zlib.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <unordered_map>

namespace fs = std::filesystem;

namespace er {
namespace {

// ---- small helpers ----
std::string asciiLower(std::string s) {
  for (char& c : s)
    if (c >= 'A' && c <= 'Z') c = char(c - 'A' + 'a');
  return s;
}

// Case-insensitive (ASCII) then byte order: the order StarDict files are sorted in.
int stardictCompare(const char* a, size_t an, const char* b, size_t bn) {
  size_t n = std::min(an, bn);
  for (size_t i = 0; i < n; ++i) {
    unsigned char x = a[i], y = b[i];
    if (x >= 'A' && x <= 'Z') x = x - 'A' + 'a';
    if (y >= 'A' && y <= 'Z') y = y - 'A' + 'a';
    if (x != y) return x < y ? -1 : 1;
  }
  if (an != bn) return an < bn ? -1 : 1;
  return 0;
}

uint32_t be32(const unsigned char* p) { return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | p[3]; }
uint64_t be64(const unsigned char* p) { return (uint64_t(be32(p)) << 32) | be32(p + 4); }

bool readFile(const std::string& path, std::string& out) {
  std::ifstream in(path, std::ios::binary);
  if (!in) return false;
  std::ostringstream ss;
  ss << in.rdbuf();
  out = ss.str();
  return true;
}

// Removes tags from html, xdxf and pango text and decodes the common entities.
std::string stripMarkup(const std::string& s) {
  std::string out;
  bool tag = false;
  for (size_t i = 0; i < s.size(); ++i) {
    char c = s[i];
    if (c == '<') {
      tag = true;
      // Block-level tags become line breaks so entries stay readable.
      auto starts = [&](const char* t) { return s.compare(i + 1, std::strlen(t), t) == 0; };
      if (starts("br") || starts("/p") || starts("/div") || starts("/li") || starts("p>") || starts("/k")) {
        if (!out.empty() && out.back() != '\n') out += '\n';
      }
    } else if (c == '>' && tag) {
      tag = false;
    } else if (!tag) {
      if (c == '&') {
        static const std::pair<const char*, const char*> ents[] = {
            {"&amp;", "&"}, {"&lt;", "<"}, {"&gt;", ">"}, {"&quot;", "\""}, {"&apos;", "'"}, {"&nbsp;", " "}};
        bool done = false;
        for (auto& e : ents) {
          size_t n = std::strlen(e.first);
          if (s.compare(i, n, e.first) == 0) {
            out += e.second;
            i += n - 1;
            done = true;
            break;
          }
        }
        if (done) continue;
      }
      out += c;
    }
  }
  while (!out.empty() && (out.back() == '\n' || out.back() == ' ')) out.pop_back();
  return out;
}

// ---- one dictionary ----
class StarDict {
 public:
  DictInfo info;

  static std::unique_ptr<StarDict> open(const std::string& ifoPath) {
    std::string text;
    if (!readFile(ifoPath, text)) return nullptr;
    std::istringstream in(text);
    std::string line;
    if (!std::getline(in, line) || line.find("StarDict's dict ifo file") == std::string::npos) return nullptr;
    auto d = std::make_unique<StarDict>();
    std::map<std::string, std::string> kv;
    while (std::getline(in, line)) {
      if (!line.empty() && line.back() == '\r') line.pop_back();
      size_t eq = line.find('=');
      if (eq != std::string::npos) kv[line.substr(0, eq)] = line.substr(eq + 1);
    }
    if (kv["bookname"].empty()) return nullptr;
    d->info.name = kv["bookname"];
    d->info.path = ifoPath;
    d->info.words = uint32_t(std::strtoul(kv["wordcount"].c_str(), nullptr, 10));
    d->offsetBytes = kv["idxoffsetbits"] == "64" ? 8 : 4;
    d->sameType = kv["sametypesequence"];
    std::string base = ifoPath.substr(0, ifoPath.size() - 4);
    d->base = base;
    if (fs::exists(base + ".idx")) d->idxPath = base + ".idx";
    else if (fs::exists(base + ".idx.gz")) return nullptr;  // compressed index: not supported
    else return nullptr;
    if (fs::exists(base + ".dict")) d->dictPath = base + ".dict";
    else if (fs::exists(base + ".dict.dz")) d->dictPath = base + ".dict.dz";
    else return nullptr;
    return d;
  }

  // All entries whose headword equals `word` ignoring ASCII case, then synonyms.
  std::vector<DictEntry> find(const std::string& word) {
    std::vector<DictEntry> out;
    if (!load()) return out;
    std::vector<uint32_t> hits;  // positions in file order
    size_t lo = 0, hi = count();
    while (lo < hi) {  // first entry >= word
      size_t mid = (lo + hi) / 2;
      Item it = item(at(mid));
      if (stardictCompare(it.word, it.len, word.data(), word.size()) < 0) lo = mid + 1;
      else hi = mid;
    }
    for (size_t i = lo; i < count(); ++i) {
      Item it = item(at(i));
      if (stardictCompare(it.word, it.len, word.data(), word.size()) != 0) break;
      hits.push_back(at(i));
      if (hits.size() >= 8) break;
    }
    auto sy = synonyms.equal_range(asciiLower(word));
    for (auto s = sy.first; s != sy.second && hits.size() < 8; ++s)
      if (s->second < fileOrder.size() && std::find(hits.begin(), hits.end(), s->second) == hits.end()) hits.push_back(s->second);
    for (uint32_t h : hits) {
      Item it = item(h);
      std::string body;
      if (!readEntry(it.offset, it.size, body)) continue;
      std::string text = decode(body);
      if (text.empty()) continue;
      out.push_back({info.name, std::string(it.word, it.len), text});
    }
    return out;
  }

 private:
  struct Item {
    const char* word = nullptr;
    size_t len = 0;
    uint64_t offset = 0;
    uint32_t size = 0;
  };

  std::string base, idxPath, dictPath, sameType;
  int offsetBytes = 4;
  bool loaded = false, loadedOk = false;
  std::string idx;
  std::vector<uint32_t> fileOrder;  // start of each idx entry, in file order (.syn indexes this)
  std::vector<uint32_t> order;      // entry numbers in lookup order; empty when the file is already sorted
  bool identity = true;
  std::unordered_multimap<std::string, uint32_t> synonyms;
  // dictzip chunk table (empty for a plain .dict)
  std::vector<uint32_t> chunkEnd;  // compressed end offset of each chunk, relative to dataStart
  uint32_t chunkLen = 0;
  size_t dataStart = 0;
  std::string dz;  // the raw .dict.dz when it is dictzip (kept so lookups need no file reads)
  std::ifstream plain;

  uint32_t at(size_t i) const { return identity ? uint32_t(i) : order[i]; }
  size_t count() const { return fileOrder.size(); }

  Item item(uint32_t entry) const {
    Item it;
    const unsigned char* p = reinterpret_cast<const unsigned char*>(idx.data()) + fileOrder[entry];
    const unsigned char* end = reinterpret_cast<const unsigned char*>(idx.data()) + idx.size();
    const unsigned char* z = static_cast<const unsigned char*>(std::memchr(p, 0, size_t(end - p)));
    it.word = reinterpret_cast<const char*>(p);
    it.len = size_t(z - p);
    it.offset = offsetBytes == 8 ? be64(z + 1) : be32(z + 1);
    it.size = be32(z + 1 + offsetBytes);
    return it;
  }

  bool load() {
    if (loaded) return loadedOk;
    loaded = true;
    if (!readFile(idxPath, idx) || idx.empty()) return false;
    // Index entries: word NUL offset size. A truncated or corrupt file ends the table where it breaks.
    const unsigned char* b = reinterpret_cast<const unsigned char*>(idx.data());
    size_t pos = 0, n = idx.size(), entryTail = size_t(offsetBytes) + 4;
    while (pos < n) {
      const void* z = std::memchr(b + pos, 0, n - pos);
      if (!z) break;
      size_t zpos = size_t(static_cast<const unsigned char*>(z) - b);
      if (zpos + 1 + entryTail > n) break;
      fileOrder.push_back(uint32_t(pos));
      pos = zpos + 1 + entryTail;
    }
    if (fileOrder.empty()) return false;
    for (size_t i = 1; i < fileOrder.size() && identity; ++i) {
      Item a = item(uint32_t(i - 1)), c = item(uint32_t(i));
      if (stardictCompare(a.word, a.len, c.word, c.len) > 0) identity = false;
    }
    if (!identity) {  // not sorted the way the format says: sort once so lookups still work
      order.resize(fileOrder.size());
      for (size_t i = 0; i < order.size(); ++i) order[i] = uint32_t(i);
      std::stable_sort(order.begin(), order.end(), [&](uint32_t x, uint32_t y) {
        Item a = item(x), c = item(y);
        return stardictCompare(a.word, a.len, c.word, c.len) < 0;
      });
    }
    loadSynonyms();
    if (!openDict()) return false;
    loadedOk = true;
    return true;
  }

  void loadSynonyms() {
    std::string s;
    if (!readFile(base + ".syn", s)) return;
    const unsigned char* b = reinterpret_cast<const unsigned char*>(s.data());
    size_t pos = 0;
    while (pos < s.size()) {
      const void* z = std::memchr(b + pos, 0, s.size() - pos);
      if (!z) break;
      size_t zpos = size_t(static_cast<const unsigned char*>(z) - b);
      if (zpos + 5 > s.size()) break;
      synonyms.emplace(asciiLower(std::string(s, pos, zpos - pos)), be32(b + zpos + 1));
      pos = zpos + 5;
    }
  }

  bool openDict() {
    if (dictPath.size() > 3 && dictPath.compare(dictPath.size() - 3, 3, ".dz") == 0) {
      if (!readFile(dictPath, dz)) return false;
      return parseDictzip();
    }
    plain.open(dictPath, std::ios::binary);
    return bool(plain);
  }

  // gzip header with an "RA" extra subfield listing the compressed size of each fixed-size chunk.
  bool parseDictzip() {
    const unsigned char* p = reinterpret_cast<const unsigned char*>(dz.data());
    size_t n = dz.size();
    if (n < 18 || p[0] != 0x1f || p[1] != 0x8b || p[2] != 8) return false;
    int flags = p[3];
    size_t pos = 10;
    if (!(flags & 4)) return false;  // no extra field: a plain gzip, not seekable
    size_t xlen = p[pos] | (p[pos + 1] << 8);
    pos += 2;
    size_t xend = pos + xlen;
    if (xend > n) return false;
    bool found = false;
    while (pos + 4 <= xend) {
      size_t len = p[pos + 2] | (p[pos + 3] << 8);
      if (p[pos] == 'R' && p[pos + 1] == 'A' && pos + 4 + len <= xend && len >= 6) {
        const unsigned char* d = p + pos + 4;
        chunkLen = d[2] | (d[3] << 8);
        size_t chunks = d[4] | (d[5] << 8);
        if (len < 6 + chunks * 2 || chunkLen == 0) return false;
        uint32_t acc = 0;
        for (size_t i = 0; i < chunks; ++i) {
          acc += d[6 + 2 * i] | (d[7 + 2 * i] << 8);
          chunkEnd.push_back(acc);
        }
        found = true;
        break;
      }
      pos += 4 + len;
    }
    if (!found) return false;
    pos = xend;
    if (flags & 8) { while (pos < n && p[pos]) ++pos; ++pos; }   // file name
    if (flags & 16) { while (pos < n && p[pos]) ++pos; ++pos; }  // comment
    if (flags & 2) pos += 2;                                     // header CRC
    if (pos >= n) return false;
    dataStart = pos;
    return true;
  }

  bool inflateChunk(size_t chunk, std::string& out) {
    if (chunk >= chunkEnd.size()) return false;
    size_t from = dataStart + (chunk ? chunkEnd[chunk - 1] : 0), to = dataStart + chunkEnd[chunk];
    if (to > dz.size() || from > to) return false;
    z_stream z{};
    if (inflateInit2(&z, -15) != Z_OK) return false;
    z.next_in = reinterpret_cast<Bytef*>(const_cast<char*>(dz.data())) + from;
    z.avail_in = uInt(to - from);
    std::string buf(chunkLen, '\0');
    z.next_out = reinterpret_cast<Bytef*>(&buf[0]);
    z.avail_out = uInt(buf.size());
    int r = inflate(&z, Z_SYNC_FLUSH);
    size_t got = buf.size() - z.avail_out;
    inflateEnd(&z);
    if (r != Z_OK && r != Z_STREAM_END && r != Z_BUF_ERROR) return false;
    out.append(buf, 0, got);
    return true;
  }

  bool readEntry(uint64_t offset, uint32_t size, std::string& out) {
    if (size == 0 || size > (16u << 20)) return false;  // empty, or absurd: a corrupt index
    out.clear();
    if (chunkLen == 0) {
      plain.clear();
      plain.seekg(std::streamoff(offset));
      out.resize(size);
      plain.read(&out[0], std::streamsize(size));
      if (size_t(plain.gcount()) != size) { out.clear(); return false; }
      return true;
    }
    size_t first = size_t(offset / chunkLen), last = size_t((offset + size - 1) / chunkLen);
    std::string joined;
    for (size_t c = first; c <= last; ++c)
      if (!inflateChunk(c, joined)) return false;
    size_t skip = size_t(offset - uint64_t(first) * chunkLen);
    if (skip + size > joined.size()) return false;
    out = joined.substr(skip, size);
    return true;
  }

  // The entry body to plain text, following sametypesequence (or per-field type letters).
  std::string decode(const std::string& body) const {
    std::string out;
    auto addField = [&](char type, const std::string& data) {
      std::string t;
      switch (type) {
        case 'm': case 'l': case 'y': case 'k': t = data; break;
        case 't': t = "/" + data + "/"; break;
        case 'h': case 'g': case 'x': case 'w': t = stripMarkup(data); break;
        default: return;  // resources, pictures, sounds
      }
      while (!t.empty() && (t.back() == '\n' || t.back() == ' ')) t.pop_back();
      if (t.empty()) return;
      if (!out.empty()) out += "\n";
      out += t;
    };
    size_t pos = 0;
    if (!sameType.empty()) {
      for (size_t i = 0; i < sameType.size() && pos <= body.size(); ++i) {
        char type = sameType[i];
        bool last = i + 1 == sameType.size();
        std::string data;
        if (last) { data = body.substr(pos); pos = body.size(); }
        else if (type >= 'a' && type <= 'z') {
          size_t z = body.find('\0', pos);
          if (z == std::string::npos) break;
          data = body.substr(pos, z - pos);
          pos = z + 1;
        } else {
          if (pos + 4 > body.size()) break;
          uint32_t len = be32(reinterpret_cast<const unsigned char*>(body.data()) + pos);
          pos += 4;
          if (pos + len > body.size()) break;
          data = body.substr(pos, len);
          pos += len;
        }
        addField(type, data);
      }
    } else {
      while (pos < body.size()) {
        char type = body[pos++];
        std::string data;
        if (type >= 'a' && type <= 'z') {
          size_t z = body.find('\0', pos);
          if (z == std::string::npos) z = body.size();
          data = body.substr(pos, z - pos);
          pos = z + 1;
        } else {
          if (pos + 4 > body.size()) break;
          uint32_t len = be32(reinterpret_cast<const unsigned char*>(body.data()) + pos);
          pos += 4;
          if (pos + len > body.size()) break;
          data = body.substr(pos, len);
          pos += len;
        }
        addField(type, data);
      }
    }
    return out;
  }
};

// ---- query forms ----
bool endsWith(const std::string& s, const char* e) {
  size_t n = std::strlen(e);
  return s.size() >= n && s.compare(s.size() - n, n, e) == 0;
}

bool isVowel(char c) { return c == 'a' || c == 'e' || c == 'i' || c == 'o' || c == 'u'; }

// Plausible base forms of an English word, most likely first. A dictionary decides which are real.
std::vector<std::string> baseForms(const std::string& w) {
  std::vector<std::string> out;
  auto add = [&](const std::string& s) {
    if (s.size() >= 2 && std::find(out.begin(), out.end(), s) == out.end()) out.push_back(s);
  };
  auto cut = [&](size_t n) { return w.substr(0, w.size() - n); };
  auto undouble = [&](const std::string& stem) {  // running -> runn -> run
    size_t n = stem.size();
    if (n >= 3 && stem[n - 1] == stem[n - 2] && !isVowel(stem[n - 1])) add(stem.substr(0, n - 1));
  };
  if (endsWith(w, "ies") && w.size() > 4) add(cut(3) + "y");
  if (endsWith(w, "ied") && w.size() > 4) add(cut(3) + "y");
  if (endsWith(w, "ier") && w.size() > 4) add(cut(3) + "y");
  if (endsWith(w, "iest") && w.size() > 5) add(cut(4) + "y");
  if (endsWith(w, "ves") && w.size() > 4) { add(cut(3) + "f"); add(cut(3) + "fe"); }
  if (endsWith(w, "es") && w.size() > 3) add(cut(2));
  if (endsWith(w, "s") && !endsWith(w, "ss") && w.size() > 2) add(cut(1));
  if (endsWith(w, "ing") && w.size() > 4) { undouble(cut(3)); add(cut(3)); add(cut(3) + "e"); }
  if (endsWith(w, "ed") && w.size() > 3) { undouble(cut(2)); add(cut(2)); add(cut(1)); }
  if (endsWith(w, "er") && w.size() > 3) { undouble(cut(2)); add(cut(2)); add(cut(1)); }
  if (endsWith(w, "est") && w.size() > 4) { undouble(cut(3)); add(cut(3)); add(cut(2)); }
  if (endsWith(w, "ly") && w.size() > 3) add(cut(2));
  return out;
}

// Base forms for -ing and -ed words only, with a stem of at least four letters. A word like "running" or
// "building" has its own entry (the noun) as well as a verb behind it, so these are shown in addition to
// an exact match. Plural and comparative endings are not: "news" and "better" are not "new" and "bet".
std::vector<std::string> verbForms(const std::string& w) {
  std::vector<std::string> out;
  auto add = [&](const std::string& s, size_t minLen = 4) {
    if (s.size() >= minLen && std::find(out.begin(), out.end(), s) == out.end()) out.push_back(s);
  };
  auto stemOf = [&](size_t n) { return w.substr(0, w.size() - n); };
  auto undouble = [&](const std::string& stem) {  // runn -> run: a doubled consonant is strong evidence, so 3 letters will do
    size_t n = stem.size();
    if (n >= 4 && stem[n - 1] == stem[n - 2] && !isVowel(stem[n - 1])) add(stem.substr(0, n - 1), 3);
  };
  if (endsWith(w, "ing") && w.size() > 5) { undouble(stemOf(3)); add(stemOf(3)); add(stemOf(3) + "e"); }
  if (endsWith(w, "ied") && w.size() > 5) add(stemOf(3) + "y");
  else if (endsWith(w, "ed") && w.size() > 4) { undouble(stemOf(2)); add(stemOf(2)); add(stemOf(1)); }
  return out;
}

// Query variants in the order they are tried.
std::vector<std::string> queryForms(const std::string& q) {
  std::vector<std::string> forms;
  auto add = [&](const std::string& s) {
    if (!s.empty() && std::find(forms.begin(), forms.end(), s) == forms.end()) forms.push_back(s);
  };
  add(q);
  std::string lower = asciiLower(q);
  add(lower);
  std::string w = lower;
  for (const char* poss : {"'s", "\xE2\x80\x99s"})  // ASCII and typographic apostrophe
    if (endsWith(w, poss)) w.resize(w.size() - std::strlen(poss));
  add(w);
  if (w.find(' ') == std::string::npos)
    for (auto& f : baseForms(w)) add(f);
  return forms;
}

bool isSpaceOrPunct(unsigned char c) {
  return c <= ' ' || std::strchr(".,;:!?\"'()[]{}<>*_-/\\|", c) != nullptr;
}

}  // namespace

std::string dictionaryQuery(const std::string& selection) {
  std::string s = selection;
  // Typographic quotes and dashes at the ends (UTF-8 sequences starting E2 80 ..).
  auto trimEnds = [&]() {
    bool changed = true;
    while (changed && !s.empty()) {
      changed = false;
      if (isSpaceOrPunct(static_cast<unsigned char>(s.front()))) { s.erase(s.begin()); changed = true; continue; }
      if (isSpaceOrPunct(static_cast<unsigned char>(s.back()))) { s.pop_back(); changed = true; continue; }
      if (s.size() >= 3 && static_cast<unsigned char>(s[0]) == 0xE2 && static_cast<unsigned char>(s[1]) == 0x80) { s.erase(0, 3); changed = true; continue; }
      size_t n = s.size();
      if (n >= 3 && static_cast<unsigned char>(s[n - 3]) == 0xE2 && static_cast<unsigned char>(s[n - 2]) == 0x80) { s.resize(n - 3); changed = true; }
    }
  };
  trimEnds();
  // Collapse inner whitespace.
  std::string out;
  bool space = false;
  for (char c : s) {
    if (c == ' ' || c == '\n' || c == '\t' || c == '\r') { space = true; continue; }
    if (space && !out.empty()) out += ' ';
    space = false;
    out += c;
  }
  if (out.empty() || out.size() > 80) return "";
  return out;
}

// ---- the set of dictionaries ----
struct Dictionaries::Impl {
  std::vector<std::unique_ptr<StarDict>> dicts;
  std::vector<DictInfo> infos;
  bool scanned = false;
};

Dictionaries::Dictionaries() : impl_(new Impl) {}
Dictionaries::~Dictionaries() = default;

std::string Dictionaries::userDir() {
  const char* xdg = std::getenv("XDG_DATA_HOME");
  const char* home = std::getenv("HOME");
  std::string base = (xdg && *xdg) ? xdg : (home ? std::string(home) + "/.local/share" : "");
  return base.empty() ? "" : base + "/pagewren/dictionaries";
}

std::vector<std::string> Dictionaries::searchDirs() {
  std::vector<std::string> out;
  if (const char* over = std::getenv("PAGEWREN_DICT_PATH")) {
    std::stringstream ss(over);
    std::string d;
    while (std::getline(ss, d, ':'))
      if (!d.empty()) out.push_back(d);
    return out;
  }
  const char* xdg = std::getenv("XDG_DATA_HOME");
  const char* home = std::getenv("HOME");
  const char* dirs = std::getenv("XDG_DATA_DIRS");
  std::string dataHome = (xdg && *xdg) ? xdg : (home ? std::string(home) + "/.local/share" : "");
  std::vector<std::string> bases;
  if (!dataHome.empty()) bases.push_back(dataHome);
  std::stringstream ss((dirs && *dirs) ? dirs : "/usr/local/share:/usr/share");
  std::string d;
  while (std::getline(ss, d, ':'))
    if (!d.empty()) bases.push_back(d);
  for (auto& b : bases) out.push_back(b + "/pagewren/dictionaries");
  for (auto& b : bases) out.push_back(b + "/stardict/dic");
  if (home) out.push_back(std::string(home) + "/.stardict/dic");
  return out;
}

void Dictionaries::rescan() {
  impl_->dicts.clear();
  impl_->infos.clear();
  impl_->scanned = true;
  std::set<std::string> seenIfo, seenNames;
  for (auto& dir : searchDirs()) {
    std::error_code ec;
    if (!fs::is_directory(dir, ec)) continue;
    fs::recursive_directory_iterator it(dir, fs::directory_options::skip_permission_denied, ec), end;
    for (; !ec && it != end; it.increment(ec)) {
      if (it.depth() > 3) { it.disable_recursion_pending(); continue; }
      std::error_code entryEc;
      if (!it->is_regular_file(entryEc) || entryEc || it->path().extension() != ".ifo") continue;
      std::string path = it->path().string();
      std::string canon = fs::weakly_canonical(it->path(), entryEc).string();
      if (!seenIfo.insert((entryEc || canon.empty()) ? path : canon).second) continue;
      auto d = StarDict::open(path);
      if (!d) {
        std::fprintf(stderr, "dict: skipping %s (not a usable StarDict dictionary)\n", path.c_str());
        continue;
      }
      if (!seenNames.insert(d->info.name).second) continue;  // the same book found in two places
      impl_->infos.push_back(d->info);
      impl_->dicts.push_back(std::move(d));
    }
  }
}

const std::vector<DictInfo>& Dictionaries::list() {
  if (!impl_->scanned) rescan();
  return impl_->infos;
}

std::vector<DictEntry> Dictionaries::lookup(const std::string& query) {
  if (!impl_->scanned) rescan();
  std::vector<DictEntry> out;
  std::string q = dictionaryQuery(query);
  if (q.empty()) return out;
  auto forms = queryForms(q);
  std::string lower = asciiLower(q);
  for (auto& d : impl_->dicts) {
    for (size_t i = 0; i < forms.size(); ++i) {
      auto hits = d->find(forms[i]);
      if (hits.empty()) continue;
      out.insert(out.end(), std::make_move_iterator(hits.begin()), std::make_move_iterator(hits.end()));
      // The word is in the dictionary as written: still show the verb behind an -ing or -ed form.
      if (forms[i] == q || forms[i] == lower) {
        int extra = 0;
        std::string have = asciiLower(out.back().headword);
        if (lower.find(' ') == std::string::npos)
          for (auto& v : verbForms(lower)) {
            if (extra >= 2) break;
            auto more = d->find(v);
            if (more.empty() || asciiLower(more[0].headword) == have) continue;
            out.insert(out.end(), std::make_move_iterator(more.begin()), std::make_move_iterator(more.end()));
            ++extra;
          }
      }
      break;  // the first form this dictionary has
    }
  }
  return out;
}

}  // namespace er
