// SPDX-License-Identifier: GPL-3.0-or-later
// Tests the StarDict reader against dictionaries built here: plain and dictzip, sorted and not,
// with synonyms, markup, multi-field entries, and corrupt files.
#include <zlib.h>

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <utility>
#include <vector>

#include "dict.h"

namespace fs = std::filesystem;

#define CHECK(c) do { if (!(c)) { std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #c); return 1; } } while (0)

namespace {

void put(const fs::path& p, const std::string& data) {
  fs::create_directories(p.parent_path());
  std::ofstream(p, std::ios::binary) << data;
}

std::string be32(uint32_t v) {
  std::string s(4, '\0');
  s[0] = char(v >> 24); s[1] = char(v >> 16); s[2] = char(v >> 8); s[3] = char(v);
  return s;
}

// A dictzip file with small chunks, so entries cross chunk boundaries.
std::string dictzip(const std::string& data, unsigned chunkLen) {
  std::vector<std::string> chunks;
  z_stream z{};
  deflateInit2(&z, 9, Z_DEFLATED, -15, 8, Z_DEFAULT_STRATEGY);
  for (size_t i = 0; i < data.size(); i += chunkLen) {
    std::string in = data.substr(i, chunkLen), out(chunkLen * 2 + 64, '\0');
    z.next_in = reinterpret_cast<Bytef*>(&in[0]);
    z.avail_in = uInt(in.size());
    z.next_out = reinterpret_cast<Bytef*>(&out[0]);
    z.avail_out = uInt(out.size());
    deflate(&z, Z_FULL_FLUSH);
    chunks.push_back(out.substr(0, out.size() - z.avail_out));
  }
  {
    std::string out(64, '\0');
    z.next_in = nullptr;
    z.avail_in = 0;
    z.next_out = reinterpret_cast<Bytef*>(&out[0]);
    z.avail_out = uInt(out.size());
    deflate(&z, Z_FINISH);
    if (chunks.empty()) chunks.push_back("");
    chunks.back() += out.substr(0, out.size() - z.avail_out);
  }
  deflateEnd(&z);
  std::string ra;
  ra += char(1); ra += char(0);
  ra += char(chunkLen & 255); ra += char(chunkLen >> 8);
  ra += char(chunks.size() & 255); ra += char(chunks.size() >> 8);
  for (auto& c : chunks) { ra += char(c.size() & 255); ra += char(c.size() >> 8); }
  std::string extra = "RA";
  extra += char(ra.size() & 255); extra += char(ra.size() >> 8);
  extra += ra;
  std::string h = "\x1f\x8b\x08\x04";
  h += std::string(4, '\0');
  h += char(2); h += char(3);
  h += char(extra.size() & 255); h += char(extra.size() >> 8);
  h += extra;
  for (auto& c : chunks) h += c;
  uint32_t crc = uint32_t(crc32(0, reinterpret_cast<const Bytef*>(data.data()), uInt(data.size())));
  h += std::string{char(crc), char(crc >> 8), char(crc >> 16), char(crc >> 24)};
  uint32_t n = uint32_t(data.size());
  h += std::string{char(n), char(n >> 8), char(n >> 16), char(n >> 24)};
  return h;
}

struct Word { std::string word, body; };

// Writes dir/<name>.{ifo,idx,dict[.dz],syn}. entries are written in the order given.
void makeDict(const fs::path& dir, const std::string& name, const std::vector<Word>& entries, const std::string& sametype,
              bool dz, const std::vector<std::pair<std::string, uint32_t>>& syn = {}) {
  std::string dict, idx;
  for (auto& e : entries) {
    idx += e.word + '\0' + be32(uint32_t(dict.size())) + be32(uint32_t(e.body.size()));
    dict += e.body;
  }
  std::string ifo = "StarDict's dict ifo file\nversion=2.4.2\nbookname=" + name + "\nwordcount=" + std::to_string(entries.size()) +
                    "\nidxfilesize=" + std::to_string(idx.size()) + "\n";
  if (!sametype.empty()) ifo += "sametypesequence=" + sametype + "\n";
  put(dir / (name + ".ifo"), ifo);
  put(dir / (name + ".idx"), idx);
  put(dir / (name + (dz ? ".dict.dz" : ".dict")), dz ? dictzip(dict, 32) : dict);
  if (!syn.empty()) {
    std::string s;
    for (auto& p : syn) s += p.first + '\0' + be32(p.second);
    put(dir / (name + ".syn"), s);
  }
}

}  // namespace

int main() {
  fs::path root = fs::temp_directory_path() / "pagewren-dict-test";
  fs::remove_all(root);
  std::vector<Word> basic = {
      {"Apple", "a round fruit that grows on trees, red or green or yellow"},
      {"box", "a container with a lid"},
      {"city", "a large town"},
      {"hello", "<b>Hello</b> &amp; welcome<br>second line"},
      {"mouse", "a small rodent"},
      {"run", "to move fast on foot"},
      {"study", "to learn about something"},
      {"turkey", "a large bird"},
      {"Turkey", "a country"},
  };
  // Sorted as StarDict says: case-insensitive first, then bytes. "Turkey" sorts before "turkey".
  std::vector<Word> sorted = basic;
  std::swap(sorted[7], sorted[8]);
  makeDict(root / "plain", "Plain Dictionary", sorted, "m", false, {{"mice", 4}});
  makeDict(root / "zipped", "Zipped Dictionary", sorted, "m", true, {{"mice", 4}});

  std::vector<Word> shuffled = {{"run", "to move fast on foot"}, {"apple", "a fruit"}, {"zebra", "a striped animal"}, {"box", "a container"}};
  makeDict(root / "unsorted", "Unsorted Dictionary", shuffled, "m", false);

  makeDict(root / "multi", "Phonetic Dictionary", {{"tomato", std::string("tuh-MAH-toh") + '\0' + "a red fruit"}}, "tm", false);
  makeDict(root / "perfield", "Typed Dictionary", {{"kiwi", std::string("m") + "a green fruit" + '\0' + "h<i>fuzzy</i> skin"}}, "", false);

  // Corrupt dictionaries must be skipped or ignored, never crash.
  put(root / "bad" / "noname.ifo", "StarDict's dict ifo file\nversion=2.4.2\nwordcount=1\n");
  put(root / "bad" / "garbage.ifo", "this is not a dictionary");
  makeDict(root / "bad", "Truncated Index", {{"alpha", "first"}, {"beta", "second"}}, "m", false);
  put(root / "bad" / "Truncated Index.idx", std::string("alpha\0", 6) + be32(0) + be32(5) + "bet");  // ends inside an entry
  makeDict(root / "bad", "Bad Offsets", {{"gamma", "third"}}, "m", false);
  put(root / "bad" / "Bad Offsets.idx", std::string("gamma\0", 6) + be32(1000000) + be32(5));
  makeDict(root / "bad", "Bad Zip", {{"delta", "fourth"}}, "m", false);
  put(root / "bad" / "Bad Zip.dict", "");
  put(root / "bad" / "Bad Zip.dict.dz", "\x1f\x8b\x08\x04 not really a dictzip file at all");
  fs::remove(root / "bad" / "Bad Zip.dict");

  // ---- query cleaning ----
  CHECK(er::dictionaryQuery("  \xE2\x80\x9C" "Hello," "\xE2\x80\x9D ") == "Hello");
  CHECK(er::dictionaryQuery("ice \n  cream.") == "ice cream");
  CHECK(er::dictionaryQuery("...") == "");
  CHECK(er::dictionaryQuery("") == "");
  CHECK(er::dictionaryQuery(std::string(200, 'a')) == "");  // a paragraph is not a word
  CHECK(er::dictionaryQuery("don't") == "don't");

  // ---- plain and dictzip, same expectations ----
  for (const char* which : {"plain", "zipped"}) {
    setenv("PAGEWREN_DICT_PATH", (root / which).c_str(), 1);
    er::Dictionaries d;
    CHECK(d.list().size() == 1);
    CHECK(d.list()[0].words == 9);
    auto r = d.lookup("apple");  // case-insensitive
    CHECK(r.size() == 1 && r[0].headword == "Apple" && r[0].text.find("round fruit") != std::string::npos);
    CHECK(d.lookup("Apple,").size() == 1);  // punctuation
    CHECK(d.lookup("\xE2\x80\x9C" "apple" "\xE2\x80\x9D").size() == 1);  // typographic quotes
    r = d.lookup("running");
    CHECK(r.size() == 1 && r[0].headword == "run");  // doubled consonant + ing
    CHECK(d.lookup("boxes").size() == 1 && d.lookup("boxes")[0].headword == "box");
    CHECK(d.lookup("studies").size() == 1 && d.lookup("studies")[0].headword == "study");
    CHECK(d.lookup("cities").size() == 1 && d.lookup("cities")[0].headword == "city");
    CHECK(d.lookup("studied").size() == 1);
    CHECK(d.lookup("Run's").size() == 1);  // possessive
    r = d.lookup("mice");  // .syn
    CHECK(r.size() == 1 && r[0].headword == "mouse");
    r = d.lookup("turkey");  // two headwords that differ only in case
    CHECK(r.size() == 2);
    r = d.lookup("hello");  // html in a plain 'm' dictionary is shown as it is
    CHECK(r.size() == 1);
    CHECK(d.lookup("zzzz").empty() && d.lookup("").empty() && d.lookup("...").empty());
    CHECK(d.lookup("a b c d e f g h i j k l m n o p q r s t u v w x y z a b c d e f g h i j k l m n o p q r s t u v w x y z").empty());
  }

  // ---- -ing and -ed words that have their own entry also show the verb ----
  {
    makeDict(root / "verbs", "Verb Dictionary",
             {{"build", "to make"}, {"building", "a structure"}, {"news", "tidings"}, {"new", "not old"}, {"string", "twine"}, {"str", "x"}}, "m", false);
    setenv("PAGEWREN_DICT_PATH", (root / "verbs").c_str(), 1);
    er::Dictionaries d;
    auto r = d.lookup("building");
    CHECK(r.size() == 2 && r[0].headword == "building" && r[1].headword == "build");
    CHECK(d.lookup("news").size() == 1);    // plurals do not add the singular
    CHECK(d.lookup("string").size() == 1);  // a stem shorter than four letters is not tried
    r = d.lookup("Building");
    CHECK(r.size() == 2);
  }

  // ---- markup, multi-field and per-field entries ----
  {
    makeDict(root / "html", "Html Dictionary", {{"hello", "<b>Hello</b> &amp; welcome<br>second line"}}, "h", true);
    setenv("PAGEWREN_DICT_PATH", (root / "html").c_str(), 1);
    er::Dictionaries d;
    auto r = d.lookup("hello");
    CHECK(r.size() == 1 && r[0].text == "Hello & welcome\nsecond line");
    setenv("PAGEWREN_DICT_PATH", (root / "multi").c_str(), 1);
    er::Dictionaries d2;
    r = d2.lookup("tomato");
    CHECK(r.size() == 1 && r[0].text == "/tuh-MAH-toh/\na red fruit");
    setenv("PAGEWREN_DICT_PATH", (root / "perfield").c_str(), 1);
    er::Dictionaries d3;
    r = d3.lookup("kiwi");
    CHECK(r.size() == 1 && r[0].text == "a green fruit\nfuzzy skin");
  }

  // ---- an index that is not sorted still works ----
  {
    setenv("PAGEWREN_DICT_PATH", (root / "unsorted").c_str(), 1);
    er::Dictionaries d;
    for (const char* w : {"run", "apple", "zebra", "box"}) CHECK(d.lookup(w).size() == 1);
    CHECK(d.lookup("zebra")[0].text == "a striped animal");
  }

  // ---- several dictionaries: results in search order; corrupt ones are skipped ----
  {
    setenv("PAGEWREN_DICT_PATH", (root / "plain").string().append(":").append((root / "zipped").string()).append(":").append((root / "bad").string()).c_str(), 1);
    er::Dictionaries d;
    CHECK(d.list().size() >= 2);
    auto r = d.lookup("run");
    CHECK(r.size() == 2 && r[0].dictionary == "Plain Dictionary" && r[1].dictionary == "Zipped Dictionary");
    // Corrupt dictionaries: found but never crash on lookup.
    CHECK(d.lookup("alpha").size() <= 1);
    CHECK(d.lookup("gamma").empty());
    CHECK(d.lookup("delta").empty());
    CHECK(d.lookup("beta").empty());  // beyond the truncated index
  }

  // ---- no dictionaries at all ----
  {
    setenv("PAGEWREN_DICT_PATH", (root / "nothing-here").c_str(), 1);
    er::Dictionaries d;
    CHECK(d.list().empty() && d.lookup("run").empty());
  }

  fs::remove_all(root);
  std::puts("dict ok");
  return 0;
}
