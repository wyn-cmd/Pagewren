// SPDX-License-Identifier: GPL-3.0-or-later
#include "export.h"

#include <cstddef>

namespace er {

namespace {

// Each line of s prefixed with "> ", so a passage with line breaks stays one quote.
std::string quoted(const std::string& s) {
  std::string out = "> ";
  for (char c : s) {
    if (c == '\r') continue;
    out += c;
    if (c == '\n') out += "> ";
  }
  return out;
}

std::string trimmed(const std::string& s) {
  size_t a = s.find_first_not_of(" \t\r\n"), b = s.find_last_not_of(" \t\r\n");
  return a == std::string::npos ? "" : s.substr(a, b - a + 1);
}

}  // namespace

std::string highlightsMarkdown(const std::string& title, const std::string& author, const std::vector<ExportItem>& items) {
  std::string out = "# " + (trimmed(title).empty() ? std::string("Highlights") : trimmed(title)) + "\n\n";
  if (!trimmed(author).empty()) out += "*" + trimmed(author) + "*\n\n";
  size_t notes = 0;
  for (auto& i : items) notes += !trimmed(i.note).empty();
  out += std::to_string(items.size()) + (items.size() == 1 ? " highlight" : " highlights");
  out += ", " + std::to_string(notes) + (notes == 1 ? " note" : " notes") + "\n\n";
  std::string chapter;
  bool first = true;
  for (auto& i : items) {
    std::string ch = trimmed(i.chapter);
    if (first || ch != chapter) {
      chapter = ch;
      if (!ch.empty()) out += "## " + ch + "\n\n";
      first = false;
    }
    out += quoted(trimmed(i.text)) + "\n\n";
    if (!trimmed(i.note).empty()) out += trimmed(i.note) + "\n\n";
  }
  return out;
}

std::string highlightsFileName(const std::string& title) {
  std::string name;
  for (char c : trimmed(title)) {
    if (c == '/' || c == '\\' || c == ':' || c == '*' || c == '?' || c == '"' || c == '<' || c == '>' || c == '|' ||
        static_cast<unsigned char>(c) < 0x20)
      c = '_';
    name += c;
  }
  if (name.size() > 80) {  // cut on a UTF-8 boundary
    size_t n = 80;
    while (n > 0 && (static_cast<unsigned char>(name[n]) & 0xC0) == 0x80) --n;
    name.resize(n);
  }
  while (!name.empty() && (name.back() == '.' || name.back() == ' ')) name.pop_back();
  if (name.empty() || name[0] == '.') name = "highlights" + name;
  return name + ".md";
}

}  // namespace er
