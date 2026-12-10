// SPDX-License-Identifier: GPL-3.0-or-later
// Widgets for highlights and notes: the colour table, the popover that appears over a selection or
// an existing highlight, and the note editor. The reader owns all state; this file only builds widgets.
#pragma once
#include <gtk/gtk.h>

#include <functional>
#include <string>
#include <vector>

#include "dict.h"

struct HighlightColor {
  const char* name;
  double r, g, b;  // 0..1
};
constexpr int kHighlightColorCount = 4;
const HighlightColor& highlight_color(int index);  // clamped

struct AnnotateActions {
  std::function<void(int color)> color;  // a colour was chosen
  std::function<void()> note;            // "Note" was pressed
  std::function<void()> define;          // "Define" was pressed
  std::function<void()> copy;            // "Copy" was pressed
  std::function<void()> editRange;       // "Edit range" was pressed (only offered for an existing highlight)
  std::function<void()> remove;          // "Remove" was pressed (only offered for an existing highlight)
  std::function<void()> closed;          // the popover went away, whatever the reason
};

// Shows the popover over `rect` (in `parent`'s coordinates). currentColor is -1 for a selection that is not
// a highlight yet. The popover unparents itself when closed.
void annotate_popover_show(GtkWidget* parent, const GdkRectangle& rect, int currentColor, bool existing, bool hasNote,
                           AnnotateActions actions);

// A footnote popover over `rect`: the note's text, with a button that goes to the note itself. The popover unparents
// itself when closed.
void annotate_note_popover_show(GtkWidget* parent, const GdkRectangle& rect, const std::string& text, std::function<void()> go);

// The dictionary answer for `query`. `entries` empty means nothing was found; `dictionaryCount` is how many
// dictionaries were searched (0: none installed, which shows where to put some). `userDir` is that folder.
void annotate_define_dialog(GtkWidget* parent, const std::string& query, const std::vector<er::DictEntry>& entries,
                            size_t dictionaryCount, const std::string& userDir);

// Modal editor for a note. `save` gets the text (possibly empty, which clears the note) when Save is pressed.
void annotate_note_dialog(GtkWidget* parent, const std::string& quote, const std::string& existing,
                          std::function<void(const std::string&)> save);
