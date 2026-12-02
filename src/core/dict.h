// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Offline dictionary lookup from StarDict files (.ifo, .idx, .dict or .dict.dz, optional .syn). No GTK,
// no crengine. Dictionaries are found in the usual folders (see Dictionaries::searchDirs) and opened
// lazily: nothing is read until the first lookup. Not thread-safe: use from one thread.
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace er {

struct DictInfo {
  std::string name;  // bookname from the .ifo
  std::string path;  // the .ifo file
  uint32_t words = 0;
};

// One dictionary's answer for a word.
struct DictEntry {
  std::string dictionary;  // bookname
  std::string headword;    // the word as the dictionary spells it
  std::string text;        // plain text; markup in html, xdxf and pango entries is removed
};

class Dictionaries {
 public:
  Dictionaries();
  ~Dictionaries();
  Dictionaries(const Dictionaries&) = delete;
  Dictionaries& operator=(const Dictionaries&) = delete;

  // Folders searched, in order: $XDG_DATA_HOME/pagewren/dictionaries, each $XDG_DATA_DIRS entry's
  // pagewren/dictionaries, then the same for stardict/dic and ~/.stardict/dic. PAGEWREN_DICT_PATH
  // (colon separated) replaces the list when set.
  static std::vector<std::string> searchDirs();
  // The folder a person should put their own dictionaries in.
  static std::string userDir();

  // Finds dictionaries again (a new folder or file since the last call). Cheap: only .ifo files are read.
  void rescan();
  const std::vector<DictInfo>& list();

  // Looks `query` up in every dictionary. The query is tried as given, then in lower case, then with
  // punctuation and a possessive removed, then with common English endings stripped (running -> run,
  // studies -> study), stopping at the first form a dictionary has. Entries come in dictionary order.
  std::vector<DictEntry> lookup(const std::string& query);

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

// Whether a word is plausible dictionary input, and the form to look up: surrounding spaces, quotes and
// punctuation removed. Empty if nothing is left or the text is too long to be a word or phrase.
std::string dictionaryQuery(const std::string& selection);

}  // namespace er
