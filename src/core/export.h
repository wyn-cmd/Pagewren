// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Plain-text export of a book's highlights and notes. No GTK, no crengine.
#include <string>
#include <vector>

namespace er {

struct ExportItem {
  std::string chapter;  // empty: no chapter
  std::string text;     // the highlighted passage
  std::string note;     // empty: no note
};

// Markdown: the title as a heading, the author and a note about how many items there are, then the items in the order
// given, grouped under a heading each time the chapter changes. A passage is a block quote, a note follows it as
// plain text. Line breaks inside a passage or note are kept (each line is quoted), and nothing is escaped beyond that:
// the text is the reader's own.
std::string highlightsMarkdown(const std::string& title, const std::string& author, const std::vector<ExportItem>& items);

// A file name for the export, without a directory: the title (or "highlights") made safe, plus ".md".
std::string highlightsFileName(const std::string& title);

}  // namespace er
