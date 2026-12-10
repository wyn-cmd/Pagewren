// SPDX-License-Identifier: GPL-3.0-or-later
#include "annotate.h"

#include <adwaita.h>

#include <algorithm>
#include <cstdio>

namespace {

constexpr HighlightColor kColors[kHighlightColorCount] = {
    {"Yellow", 1.00, 0.86, 0.20},
    {"Green", 0.42, 0.80, 0.40},
    {"Blue", 0.38, 0.68, 0.95},
    {"Pink", 0.96, 0.50, 0.70},
};

struct PopoverState {
  AnnotateActions actions;
  bool acted = false;  // an action already ran and closed the popover itself
};

std::string hex(const HighlightColor& c) {
  char b[16];
  std::snprintf(b, sizeof b, "#%02x%02x%02x", int(c.r * 255), int(c.g * 255), int(c.b * 255));
  return b;
}

void popdownAnd(GtkWidget* button, const std::function<void()>& fn) {
  // The action runs first: closing the popover clears a pending selection that the action may need.
  GtkWidget* pop = gtk_widget_get_ancestor(button, GTK_TYPE_POPOVER);
  if (fn) fn();
  if (pop) gtk_popover_popdown(GTK_POPOVER(pop));
}

GtkWidget* actionButton(const char* icon, const char* label, std::function<void()>* fn) {
  GtkWidget* b = gtk_button_new();
  GtkWidget* box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
  gtk_box_append(GTK_BOX(box), gtk_image_new_from_icon_name(icon));
  gtk_box_append(GTK_BOX(box), gtk_label_new(label));
  gtk_button_set_child(GTK_BUTTON(b), box);
  gtk_widget_add_css_class(b, "flat");
  g_object_set_data_full(G_OBJECT(b), "fn", fn, [](gpointer p) { delete static_cast<std::function<void()>*>(p); });
  g_signal_connect(b, "clicked", G_CALLBACK(+[](GtkButton* btn, gpointer) {
    auto* f = static_cast<std::function<void()>*>(g_object_get_data(G_OBJECT(btn), "fn"));
    popdownAnd(GTK_WIDGET(btn), f ? *f : std::function<void()>());
  }), nullptr);
  return b;
}

}  // namespace

const HighlightColor& highlight_color(int index) { return kColors[std::clamp(index, 0, kHighlightColorCount - 1)]; }

void annotate_popover_show(GtkWidget* parent, const GdkRectangle& rect, int currentColor, bool existing, bool hasNote,
                           AnnotateActions actions) {
  auto* st = new PopoverState{std::move(actions)};
  GtkWidget* pop = gtk_popover_new();
  gtk_widget_set_parent(pop, parent);
  gtk_popover_set_pointing_to(GTK_POPOVER(pop), &rect);
  gtk_popover_set_position(GTK_POPOVER(pop), GTK_POS_BOTTOM);
  gtk_popover_set_autohide(GTK_POPOVER(pop), TRUE);
  gtk_popover_set_has_arrow(GTK_POPOVER(pop), TRUE);

  GtkWidget* col = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
  gtk_widget_set_margin_top(col, 4);
  gtk_widget_set_margin_bottom(col, 4);
  gtk_widget_set_margin_start(col, 4);
  gtk_widget_set_margin_end(col, 4);

  GtkWidget* swatches = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
  gtk_widget_set_halign(swatches, GTK_ALIGN_CENTER);
  for (int i = 0; i < kHighlightColorCount; ++i) {
    GtkWidget* b = gtk_button_new();
    GtkWidget* l = gtk_label_new(nullptr);
    std::string mark = std::string("<span foreground=\"") + hex(kColors[i]) + "\" size=\"xx-large\">" +
                       (i == currentColor ? "◉" : "●") + "</span>";
    gtk_label_set_markup(GTK_LABEL(l), mark.c_str());
    gtk_button_set_child(GTK_BUTTON(b), l);
    gtk_widget_add_css_class(b, "flat");
    gtk_widget_set_tooltip_text(b, kColors[i].name);
    // Accessible name: the colour, not the glyph.
    gtk_accessible_update_property(GTK_ACCESSIBLE(b), GTK_ACCESSIBLE_PROPERTY_LABEL,
                                   (std::string(kColors[i].name) + " highlight").c_str(), -1);
    g_object_set_data(G_OBJECT(b), "color", GINT_TO_POINTER(i + 1));
    g_signal_connect(b, "clicked", G_CALLBACK((+[](GtkButton* btn, gpointer d) {
      auto* s = static_cast<PopoverState*>(d);
      int color = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(btn), "color")) - 1;
      std::function<void()> fn = [s, color] { if (s->actions.color) s->actions.color(color); };
      s->acted = true;
      popdownAnd(GTK_WIDGET(btn), fn);
    })), st);
    gtk_box_append(GTK_BOX(swatches), b);
  }
  gtk_box_append(GTK_BOX(col), swatches);

  auto wrap = [st](std::function<void()> AnnotateActions::*member) {
    return new std::function<void()>([st, member] { st->acted = true; if (st->actions.*member) (st->actions.*member)(); });
  };
  gtk_box_append(GTK_BOX(col), actionButton("document-edit-symbolic", hasNote ? "Edit note" : "Add note", wrap(&AnnotateActions::note)));
  gtk_box_append(GTK_BOX(col), actionButton("system-search-symbolic", "Define", wrap(&AnnotateActions::define)));
  gtk_box_append(GTK_BOX(col), actionButton("edit-copy-symbolic", "Copy", wrap(&AnnotateActions::copy)));
  if (existing) gtk_box_append(GTK_BOX(col), actionButton("edit-select-all-symbolic", "Edit range", wrap(&AnnotateActions::editRange)));
  if (existing) gtk_box_append(GTK_BOX(col), actionButton("user-trash-symbolic", "Remove highlight", wrap(&AnnotateActions::remove)));
  gtk_popover_set_child(GTK_POPOVER(pop), col);

  g_object_set_data_full(G_OBJECT(pop), "state", st, [](gpointer p) { delete static_cast<PopoverState*>(p); });
  g_signal_connect(pop, "closed", G_CALLBACK(+[](GtkPopover* p, gpointer) {
    auto* s = static_cast<PopoverState*>(g_object_get_data(G_OBJECT(p), "state"));
    if (s && s->actions.closed) s->actions.closed();
    // Unparent outside the signal emission; the state is freed with the popover.
    g_idle_add_full(G_PRIORITY_DEFAULT_IDLE, +[](gpointer w) -> gboolean {
      gtk_widget_unparent(GTK_WIDGET(w));
      return G_SOURCE_REMOVE;
    }, g_object_ref(p), g_object_unref);
  }), nullptr);
  gtk_popover_popup(GTK_POPOVER(pop));
}

void annotate_note_popover_show(GtkWidget* parent, const GdkRectangle& rect, const std::string& text, std::function<void()> go) {
  GtkWidget* pop = gtk_popover_new();
  gtk_widget_set_parent(pop, parent);
  gtk_popover_set_pointing_to(GTK_POPOVER(pop), &rect);
  gtk_popover_set_position(GTK_POPOVER(pop), GTK_POS_BOTTOM);
  gtk_popover_set_autohide(GTK_POPOVER(pop), TRUE);

  GtkWidget* col = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
  gtk_widget_set_margin_top(col, 10);
  gtk_widget_set_margin_bottom(col, 8);
  gtk_widget_set_margin_start(col, 12);
  gtk_widget_set_margin_end(col, 12);
  GtkWidget* label = gtk_label_new(text.c_str());
  gtk_label_set_wrap(GTK_LABEL(label), TRUE);
  gtk_label_set_wrap_mode(GTK_LABEL(label), PANGO_WRAP_WORD_CHAR);
  gtk_label_set_xalign(GTK_LABEL(label), 0);
  gtk_label_set_selectable(GTK_LABEL(label), TRUE);
  gtk_label_set_max_width_chars(GTK_LABEL(label), 48);
  GtkWidget* scroll = gtk_scrolled_window_new();
  gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), label);
  gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
  gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(scroll), TRUE);
  gtk_scrolled_window_set_max_content_height(GTK_SCROLLED_WINDOW(scroll), 260);
  gtk_scrolled_window_set_min_content_width(GTK_SCROLLED_WINDOW(scroll), 300);
  gtk_box_append(GTK_BOX(col), scroll);
  GtkWidget* goButton = gtk_button_new_with_label("Go to note");
  gtk_widget_add_css_class(goButton, "flat");
  gtk_widget_set_halign(goButton, GTK_ALIGN_END);
  g_object_set_data_full(G_OBJECT(goButton), "fn", new std::function<void()>(std::move(go)),
                         [](gpointer p) { delete static_cast<std::function<void()>*>(p); });
  g_signal_connect(goButton, "clicked", G_CALLBACK(+[](GtkButton* btn, gpointer) {
    auto* f = static_cast<std::function<void()>*>(g_object_get_data(G_OBJECT(btn), "fn"));
    popdownAnd(GTK_WIDGET(btn), f ? *f : std::function<void()>());
  }), nullptr);
  gtk_box_append(GTK_BOX(col), goButton);
  gtk_popover_set_child(GTK_POPOVER(pop), col);
  g_signal_connect(pop, "closed", G_CALLBACK(+[](GtkPopover* p, gpointer) {
    g_idle_add_full(G_PRIORITY_DEFAULT_IDLE, +[](gpointer w) -> gboolean {
      gtk_widget_unparent(GTK_WIDGET(w));
      return G_SOURCE_REMOVE;
    }, g_object_ref(p), g_object_unref);
  }), nullptr);
  gtk_popover_popup(GTK_POPOVER(pop));
}

void annotate_define_dialog(GtkWidget* parent, const std::string& query, const std::vector<er::DictEntry>& entries,
                            size_t dictionaryCount, const std::string& userDir) {
  AdwDialog* d = adw_dialog_new();
  adw_dialog_set_title(d, query.empty() ? "Define" : query.c_str());
  adw_dialog_set_content_width(d, 460);
  adw_dialog_set_content_height(d, 420);
  GtkWidget* body = nullptr;
  if (entries.empty()) {
    GtkWidget* page = adw_status_page_new();
    adw_status_page_set_icon_name(ADW_STATUS_PAGE(page), "system-search-symbolic");
    gtk_widget_add_css_class(page, "compact");
    std::string title, desc;
    if (query.empty()) {
      title = "Select a word";
      desc = "Select a single word or a short phrase to look it up.";
    } else if (dictionaryCount == 0) {
      title = "No dictionaries installed";
      desc = "Pagewren reads StarDict dictionaries (.ifo, .idx and .dict or .dict.dz files). Put one in a folder of its own in:\n\n" +
             (userDir.empty() ? std::string("~/.local/share/pagewren/dictionaries") : userDir) +
             "\n\nand look the word up again.";
    } else {
      title = "No definition found";
      desc = "“" + query + "” is not in the installed dictionaries.";
    }
    adw_status_page_set_title(ADW_STATUS_PAGE(page), title.c_str());
    adw_status_page_set_description(ADW_STATUS_PAGE(page), desc.c_str());
    body = page;
  } else {
    GtkWidget* col = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_widget_set_margin_top(col, 14);
    gtk_widget_set_margin_bottom(col, 18);
    gtk_widget_set_margin_start(col, 18);
    gtk_widget_set_margin_end(col, 18);
    std::string lastDict;
    bool first = true;
    for (auto& e : entries) {
      if (e.dictionary != lastDict) {  // one heading per dictionary
        lastDict = e.dictionary;
        GtkWidget* h = gtk_label_new(e.dictionary.c_str());
        gtk_widget_add_css_class(h, "caption-heading");
        gtk_widget_add_css_class(h, "dim-label");
        gtk_label_set_xalign(GTK_LABEL(h), 0);
        if (!first) gtk_widget_set_margin_top(h, 12);
        gtk_box_append(GTK_BOX(col), h);
      }
      first = false;
      GtkWidget* word = gtk_label_new(e.headword.c_str());
      gtk_widget_add_css_class(word, "title-3");
      gtk_label_set_xalign(GTK_LABEL(word), 0);
      gtk_box_append(GTK_BOX(col), word);
      // The entry text starts with the headword and part-of-speech lines in WordNet; show it as it is.
      GtkWidget* text = gtk_label_new(e.text.c_str());
      gtk_label_set_use_markup(GTK_LABEL(text), FALSE);  // dictionary text may contain & or <
      gtk_label_set_wrap(GTK_LABEL(text), TRUE);
      gtk_label_set_wrap_mode(GTK_LABEL(text), PANGO_WRAP_WORD_CHAR);
      gtk_label_set_xalign(GTK_LABEL(text), 0);
      gtk_label_set_selectable(GTK_LABEL(text), TRUE);
      gtk_box_append(GTK_BOX(col), text);
    }
    GtkWidget* scroll = gtk_scrolled_window_new();
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), col);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    body = scroll;
  }
  GtkWidget* view = adw_toolbar_view_new();
  adw_toolbar_view_add_top_bar(ADW_TOOLBAR_VIEW(view), adw_header_bar_new());
  adw_toolbar_view_set_content(ADW_TOOLBAR_VIEW(view), body);
  adw_dialog_set_child(d, view);
  adw_dialog_set_focus(d, body);  // not on a selectable label, which would show a cursor and select its text
  adw_dialog_present(d, parent);
}

void annotate_note_dialog(GtkWidget* parent, const std::string& quote, const std::string& existing,
                          std::function<void(const std::string&)> save) {
  std::string q = quote;
  if (q.size() > 160) {  // cut on a character boundary
    size_t n = 160;
    while (n > 0 && (static_cast<unsigned char>(q[n]) & 0xC0) == 0x80) --n;
    q = q.substr(0, n) + "…";
  }
  AdwDialog* d = adw_alert_dialog_new("Note", ("“" + q + "”").c_str());
  adw_alert_dialog_add_responses(ADW_ALERT_DIALOG(d), "cancel", "Cancel", "save", "Save", nullptr);
  adw_alert_dialog_set_response_appearance(ADW_ALERT_DIALOG(d), "save", ADW_RESPONSE_SUGGESTED);
  adw_alert_dialog_set_default_response(ADW_ALERT_DIALOG(d), "save");
  adw_alert_dialog_set_close_response(ADW_ALERT_DIALOG(d), "cancel");
  GtkWidget* text = gtk_text_view_new();
  gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(text), GTK_WRAP_WORD_CHAR);
  gtk_text_view_set_left_margin(GTK_TEXT_VIEW(text), 8);
  gtk_text_view_set_right_margin(GTK_TEXT_VIEW(text), 8);
  gtk_text_view_set_top_margin(GTK_TEXT_VIEW(text), 6);
  gtk_text_view_set_bottom_margin(GTK_TEXT_VIEW(text), 6);
  gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(text)), existing.c_str(), -1);
  GtkWidget* scroll = gtk_scrolled_window_new();
  gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), text);
  gtk_scrolled_window_set_min_content_height(GTK_SCROLLED_WINDOW(scroll), 120);
  gtk_widget_add_css_class(scroll, "card");
  adw_alert_dialog_set_extra_child(ADW_ALERT_DIALOG(d), scroll);
  gtk_accessible_update_property(GTK_ACCESSIBLE(text), GTK_ACCESSIBLE_PROPERTY_LABEL, "Note text", -1);
  auto* fn = new std::function<void(const std::string&)>(std::move(save));
  g_object_set_data_full(G_OBJECT(d), "save", fn, [](gpointer p) { delete static_cast<std::function<void(const std::string&)>*>(p); });
  g_object_set_data(G_OBJECT(d), "text", text);
  g_signal_connect(d, "response", G_CALLBACK((+[](AdwAlertDialog* dlg, const char* response, gpointer) {
    if (std::string(response) != "save") return;
    auto* f = static_cast<std::function<void(const std::string&)>*>(g_object_get_data(G_OBJECT(dlg), "save"));
    GtkTextBuffer* buf = gtk_text_view_get_buffer(GTK_TEXT_VIEW(g_object_get_data(G_OBJECT(dlg), "text")));
    GtkTextIter a, b;
    gtk_text_buffer_get_bounds(buf, &a, &b);
    char* s = gtk_text_buffer_get_text(buf, &a, &b, FALSE);
    std::string out = s ? s : "";
    g_free(s);
    // Trim surrounding whitespace so a note of only spaces counts as empty.
    size_t i = out.find_first_not_of(" \t\r\n"), j = out.find_last_not_of(" \t\r\n");
    out = i == std::string::npos ? "" : out.substr(i, j - i + 1);
    if (f && *f) (*f)(out);
  })), nullptr);
  adw_dialog_present(d, parent);
  gtk_widget_grab_focus(text);
}
