// SPDX-License-Identifier: GPL-3.0-or-later
// Library window: a grid of covers backed by the store. The grid recycles its widgets, so only the
// visible covers are decoded and held in memory. Importing a book (hash, copy, metadata, cover) runs
// on a worker thread, one book at a time; every store call happens on the main thread.
#include "library.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <filesystem>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "engine.h"
#include "prefs.h"
#include "reader.h"
#include "statistics.h"
#include "store.h"
#include "updater.h"

namespace {

constexpr int kThumbW = 300, kThumbH = 450;  // stored thumbnail box (2x the card, for HiDPI)
constexpr int kCoverW = 150, kCoverH = 225;  // card cover size in logical pixels
constexpr int kShelfCoverW = 100, kShelfCoverH = 150;  // continue-reading cover size

// The status filter and the sort order of the grid. Both apply on top of the search.
enum class StatusFilter { All, New, Reading, Finished };
enum class SortOrder { Recent, Title, Author, Series, Added, Progress };

// A book shows "Finished" from this progress on (the same threshold as the card's status label).
constexpr double kFinishedAt = 0.995;

bool inStatus(const er::LibraryEntry& e, StatusFilter f) {
  switch (f) {
    case StatusFilter::All: return true;
    case StatusFilter::New: return !e.started;
    case StatusFilter::Reading: return e.started && e.progress < kFinishedAt;
    case StatusFilter::Finished: return e.started && e.progress >= kFinishedAt;
  }
  return true;
}

// Case-folded text, for comparing titles and authors.
std::string foldText(const std::string& s) {
  gchar* f = g_utf8_casefold(s.c_str(), -1);
  std::string out = f;
  g_free(f);
  return out;
}

// "Series #2", "Series #1.5", or just "Series" when the book has no number.
std::string seriesLabel(const er::LibraryEntry& e) {
  if (e.series.empty()) return "";
  if (e.seriesIndex <= 0) return e.series;
  char n[32];
  std::snprintf(n, sizeof n, "%g", e.seriesIndex);
  return e.series + " #" + n;
}

struct Library;
struct Card;
GtkWidget* g_window = nullptr;
GtkWidget* shelfCard(Library* lib, const er::LibraryEntry& e);

// Collapse whitespace; a line break inside a metadata field (some books list authors one per line)
// becomes a comma.
std::string tidy(const std::string& s) {
  std::string out;
  bool space = false, newline = false;
  for (unsigned char c : s) {
    if (std::isspace(c)) {
      space = true;
      newline = newline || c == '\n' || c == '\r';
      continue;
    }
    if (space && !out.empty()) out += newline ? ", " : " ";
    space = newline = false;
    out += static_cast<char>(c);
  }
  return out;
}

bool writePng(const er::PageImage& img, const std::string& path) {
  cairo_surface_t* s = cairo_image_surface_create_for_data(const_cast<uint8_t*>(img.pixels.data()), CAIRO_FORMAT_RGB24,
                                                           img.width, img.height, img.stride);
  std::string tmp = path + ".part";
  bool ok = cairo_surface_write_to_png(s, tmp.c_str()) == CAIRO_STATUS_SUCCESS;
  cairo_surface_destroy(s);
  std::error_code ec;
  if (ok) std::filesystem::rename(tmp, path, ec);
  if (!ok || ec) { std::filesystem::remove(tmp, ec); return false; }
  return true;
}

// The words of a search, Unicode case-folded and split on white space. Every word must appear in a book's
// title or author for the book to match.
std::vector<std::string> searchWords(const char* text) {
  gchar* folded = g_utf8_casefold(text ? text : "", -1);
  std::string s = folded;
  g_free(folded);
  std::vector<std::string> words;
  std::string cur;
  for (char c : s) {
    if (std::isspace(static_cast<unsigned char>(c))) {
      if (!cur.empty()) words.push_back(cur);
      cur.clear();
    } else {
      cur += c;
    }
  }
  if (!cur.empty()) words.push_back(cur);
  return words;
}

// ---- importing ----
struct Summary {
  int added = 0, duplicates = 0;
  std::vector<std::string> failed;  // "file: reason"
  std::string lastTitle;
};

struct ImportJob {
  std::shared_ptr<Library> lib;
  std::string src;
  // results, filled by the worker
  std::string hash, title, author, error;
  bool copied = false;  // the worker created the copy (so it may delete it again)
  bool openAfter = false;  // open the library copy in a reader once it is in the library
  std::string series;      // from the book, if it names one
  double seriesIndex = 0;
};

struct Library : std::enable_shared_from_this<Library> {
  GtkApplication* app = nullptr;
  er::Store* store = nullptr;
  GtkWidget *window = nullptr, *toasts = nullptr, *stack = nullptr, *grid = nullptr, *spinner = nullptr;
  GtkStringList* ids = nullptr;  // item strings are decimal entry ids
  GtkSingleSelection* selection = nullptr;
  std::vector<er::LibraryEntry> entries;
  std::unordered_map<std::string, size_t> index;  // id string -> position in entries
  bool closed = false, importing = false;
  std::deque<std::string> queue;
  std::unordered_set<std::string> openAfter;  // source paths to open in a reader after import
  Summary summary;
  GtkWidget *searchBar = nullptr, *searchEntry = nullptr, *findButton = nullptr;  // Ctrl+F: narrows the grid by title and author
  bool resettingSearch = false;
  StatusFilter status = StatusFilter::All;
  SortOrder order = SortOrder::Recent;
  GtkWidget *statusDrop = nullptr, *sortDrop = nullptr;  // in the search bar, beside the entry
  std::vector<std::string> query;                          // folded search words; empty shows every book
  GtkWidget *shelf = nullptr, *shelfRow = nullptr;         // continue-reading row above the grid, hidden when empty

  bool matches(const er::LibraryEntry& e) const {
    if (!inStatus(e, status)) return false;
    if (query.empty()) return true;
    gchar* f = g_utf8_casefold((e.title + " " + e.author + " " + e.series).c_str(), -1);
    std::string hay = f;
    g_free(f);
    for (auto& w : query)
      if (hay.find(w) == std::string::npos) return false;
    return true;
  }

  const er::LibraryEntry* find(const char* id) const {
    auto it = index.find(id ? id : "");
    return it == index.end() ? nullptr : &entries[it->second];
  }

  void toast(const std::string& text) {
    AdwToast* t = adw_toast_new(text.c_str());
    adw_toast_set_timeout(t, 4);
    adw_toast_overlay_add_toast(ADW_TOAST_OVERLAY(toasts), t);
  }

  void showPage() {
    const char* page = "grid";
    if (entries.empty()) page = "empty";
    else if (g_list_model_get_n_items(G_LIST_MODEL(ids)) == 0) page = "nomatch";
    gtk_stack_set_visible_child_name(GTK_STACK(stack), page);
  }

  // Orders the shown books (indices into entries). Recent keeps the store's order, last read or added
  // first. Title and author compare case-folded text; a book without an author sorts after the others.
  void sortIndices(std::vector<size_t>& v) const {
    if (order == SortOrder::Recent) return;
    if (order == SortOrder::Added) {
      std::stable_sort(v.begin(), v.end(), [&](size_t x, size_t y) { return entries[x].added > entries[y].added; });
      return;
    }
    if (order == SortOrder::Progress) {
      std::stable_sort(v.begin(), v.end(), [&](size_t x, size_t y) { return entries[x].progress > entries[y].progress; });
      return;
    }
    std::vector<std::string> title(entries.size()), author(entries.size()), series(entries.size());
    for (size_t i : v) {
      title[i] = foldText(entries[i].title);
      author[i] = foldText(entries[i].author);
      series[i] = foldText(entries[i].series);
    }
    if (order == SortOrder::Series) {  // a series together, in reading order; books with no series after the others
      std::stable_sort(v.begin(), v.end(), [&](size_t x, size_t y) {
        if (series[x].empty() != series[y].empty()) return series[y].empty();
        if (series[x] != series[y]) return series[x] < series[y];
        if (entries[x].seriesIndex != entries[y].seriesIndex) return entries[x].seriesIndex < entries[y].seriesIndex;
        return title[x] < title[y];
      });
      return;
    }
    if (order == SortOrder::Title) {
      std::stable_sort(v.begin(), v.end(), [&](size_t x, size_t y) {
        if (title[x] != title[y]) return title[x] < title[y];
        return author[x] < author[y];
      });
    } else {
      std::stable_sort(v.begin(), v.end(), [&](size_t x, size_t y) {
        if (author[x].empty() != author[y].empty()) return author[y].empty();
        if (author[x] != author[y]) return author[x] < author[y];
        return title[x] < title[y];
      });
    }
  }

  // Replace the whole model. The index covers every book; the grid shows the ones that match the search.
  void reload() {
    guint old = g_list_model_get_n_items(G_LIST_MODEL(ids));
    entries = store->libraryEntries();
    index.clear();
    std::vector<size_t> shown;
    for (size_t i = 0; i < entries.size(); ++i) {
      index[std::to_string(entries[i].id)] = i;
      if (matches(entries[i])) shown.push_back(i);
    }
    sortIndices(shown);
    std::vector<std::string> text;
    for (size_t i : shown) text.push_back(std::to_string(entries[i].id));
    std::vector<const char*> arr;
    for (auto& t : text) arr.push_back(t.c_str());
    arr.push_back(nullptr);
    gtk_string_list_splice(ids, 0, old, arr.data());
    showPage();
    rebuildShelf();
    if (findButton) gtk_widget_set_sensitive(findButton, !entries.empty());
  }

  // Cheap refresh when the window regains focus (reading elsewhere changes progress and order).
  // Same books in the same order: rebind only the rows that changed, which keeps the scroll position.
  void refresh() {
    if (!query.empty() || status != StatusFilter::All || order != SortOrder::Recent) {  // grid positions no longer match entries positions: rebuild instead
      reload();
      return;
    }
    auto fresh = store->libraryEntries();
    bool sameOrder = fresh.size() == entries.size();
    for (size_t i = 0; sameOrder && i < fresh.size(); ++i) sameOrder = fresh[i].id == entries[i].id;
    if (!sameOrder) { reload(); return; }
    bool shelfChanged = false;
    for (size_t i = 0; i < fresh.size(); ++i) {
      bool changed = fresh[i].started != entries[i].started || fresh[i].progress != entries[i].progress ||
                     fresh[i].series != entries[i].series || fresh[i].seriesIndex != entries[i].seriesIndex;
      entries[i] = fresh[i];
      if (changed) {
        shelfChanged = true;
        g_list_model_items_changed(G_LIST_MODEL(ids), static_cast<guint>(i), 1, 1);
      }
    }
    if (shelfChanged) rebuildShelf();
  }

  // The continue-reading row: books begun and not finished, in the store's order (last read first). It is
  // shown while the grid shows the whole library, and hidden while a search or status filter narrows it.
  void rebuildShelf() {
    if (!shelfRow) return;
    while (GtkWidget* c = gtk_widget_get_first_child(shelfRow)) gtk_box_remove(GTK_BOX(shelfRow), c);
    bool show = query.empty() && status == StatusFilter::All;
    int count = 0;
    for (auto& e : entries) {
      if (!show || !e.started || e.progress >= kFinishedAt) continue;
      gtk_box_append(GTK_BOX(shelfRow), shelfCard(this, e));
      ++count;
    }
    gtk_widget_set_visible(shelf, count > 0);
  }

  void addFiles(const std::vector<std::string>& files) {
    for (auto& f : files) queue.push_back(f);
    startNext();
  }

  void startNext();
  void finishBatch();
  void askRemove(const std::string& id);
  void askEdit(const std::string& id);
};

void importWorker(GTask* task, gpointer, gpointer data, GCancellable*) {
  ImportJob* j = static_cast<ImportJob*>(data);
  er::Store& store = *j->lib->store;  // path helpers only: immutable, safe off the main thread
  j->hash = er::hashFile(j->src);
  if (j->hash.empty()) {
    j->error = "the file could not be read";
    g_task_return_boolean(task, TRUE);
    return;
  }
  std::string dest = store.bookFilePath(j->hash);
  std::error_code ec;
  if (!std::filesystem::exists(dest, ec)) {
    std::string part = dest + ".part";
    std::filesystem::copy_file(j->src, part, std::filesystem::copy_options::overwrite_existing, ec);
    if (!ec) std::filesystem::rename(part, dest, ec);
    if (ec) {
      std::error_code ignore;
      std::filesystem::remove(part, ignore);
      j->error = "could not copy it into the library (" + ec.message() + ")";
      g_task_return_boolean(task, TRUE);
      return;
    }
    j->copied = true;
  }
  er::BookInfo info;
  if (!er::Engine::readInfo(dest, kThumbW, kThumbH, info)) {
    std::error_code ignore;
    if (j->copied) std::filesystem::remove(dest, ignore);
    j->error = "it is not a readable book (it may be damaged, DRM-protected or an unsupported format)";
    g_task_return_boolean(task, TRUE);
    return;
  }
  if (info.hasCover) writePng(info.cover, store.coverFilePath(j->hash));
  j->title = tidy(info.title);
  if (j->title.empty() || j->title == j->hash) j->title = std::filesystem::path(j->src).stem().string();
  j->author = tidy(info.author);
  j->series = tidy(info.series);
  j->seriesIndex = info.seriesIndex;
  g_task_return_boolean(task, TRUE);
}

void importDone(GObject*, GAsyncResult*, gpointer data) {
  ImportJob* j = static_cast<ImportJob*>(data);
  std::shared_ptr<Library> lib = j->lib;
  if (lib->closed) return;
  std::string name = std::filesystem::path(j->src).filename().string();
  Summary& s = lib->summary;
  bool inLibrary = false;
  if (!j->error.empty()) {
    s.failed.push_back(name + ": " + j->error);
  } else if (lib->store->libraryEntryByHash(j->hash)) {
    ++s.duplicates;
    s.lastTitle = j->title;
    inLibrary = true;
  } else if (lib->store->addLibraryEntry(j->hash, j->title, j->author, j->series, j->seriesIndex)) {
    ++s.added;
    s.lastTitle = j->title;
    inLibrary = true;
  } else {
    std::error_code ignore;
    if (j->copied) {
      std::filesystem::remove(lib->store->bookFilePath(j->hash), ignore);
      std::filesystem::remove(lib->store->coverFilePath(j->hash), ignore);
    }
    s.failed.push_back(name + ": the library database could not be updated");
  }
  lib->importing = false;
  if (inLibrary && j->openAfter) reader_window_open(lib->app, lib->store->bookFilePath(j->hash), lib->store);
  lib->startNext();
}

void Library::startNext() {
  if (importing || closed) return;
  if (queue.empty()) {
    finishBatch();
    return;
  }
  importing = true;
  gtk_widget_set_visible(spinner, TRUE);
  gtk_spinner_set_spinning(GTK_SPINNER(spinner), TRUE);
  ImportJob* j = new ImportJob{shared_from_this(), queue.front(), "", "", "", "", false, false, "", 0};
  queue.pop_front();
  j->openAfter = openAfter.erase(j->src) > 0;
  GTask* t = g_task_new(nullptr, nullptr, importDone, j);
  g_task_set_task_data(t, j, [](gpointer p) { delete static_cast<ImportJob*>(p); });
  g_task_run_in_thread(t, importWorker);
  g_object_unref(t);
}

void Library::finishBatch() {
  gtk_spinner_set_spinning(GTK_SPINNER(spinner), FALSE);  // no animation frames while idle
  gtk_widget_set_visible(spinner, FALSE);
  Summary s = std::move(summary);
  summary = Summary();
  if (s.added + s.duplicates + static_cast<int>(s.failed.size()) == 0) return;
  if (s.added) reload();
  std::string msg;
  int total = s.added + s.duplicates + static_cast<int>(s.failed.size());
  if (total == 1) {
    if (s.added) msg = "Added “" + s.lastTitle + "”";
    else if (s.duplicates) msg = "“" + s.lastTitle + "” is already in your library";
    else msg = "Could not add " + s.failed[0];
  } else {
    if (s.added) msg += "Added " + std::to_string(s.added) + (s.added == 1 ? " book" : " books");
    if (s.duplicates) msg += std::string(msg.empty() ? "" : ", ") + std::to_string(s.duplicates) + " already in your library";
    if (!s.failed.empty()) msg += std::string(msg.empty() ? "" : ", ") + std::to_string(s.failed.size()) + " could not be added (" + s.failed[0] + ")";
  }
  toast(msg);
}

// ---- removing ----
struct RemoveData {
  std::shared_ptr<Library> lib;
  int64_t id;
};

void removeResponse(AdwAlertDialog*, const char* response, gpointer data) {
  RemoveData* d = static_cast<RemoveData*>(data);
  Library& lib = *d->lib;
  if (lib.closed || std::string(response) != "remove") return;
  const er::LibraryEntry* e = lib.find(std::to_string(d->id).c_str());
  if (!e) return;
  std::string title = e->title, path = e->path;
  if (lib.store->removeLibraryEntry(d->id)) {
    reader_window_close(path);
    lib.reload();
    lib.toast("Removed “" + title + "”");
  } else {
    lib.toast("Could not delete the copy of “" + title + "”. It is still in your library.");
  }
}

void Library::askRemove(const std::string& id) {
  const er::LibraryEntry* e = find(id.c_str());
  if (!e) return;
  std::string heading = "Remove “" + e->title + "”?";
  AdwDialog* d = adw_alert_dialog_new(heading.c_str(),
                                      "This deletes Pagewren’s copy of the book and your reading position. "
                                      "The original file you added is not affected.");
  adw_alert_dialog_add_responses(ADW_ALERT_DIALOG(d), "cancel", "Cancel", "remove", "Remove", nullptr);
  adw_alert_dialog_set_response_appearance(ADW_ALERT_DIALOG(d), "remove", ADW_RESPONSE_DESTRUCTIVE);
  adw_alert_dialog_set_default_response(ADW_ALERT_DIALOG(d), "cancel");
  adw_alert_dialog_set_close_response(ADW_ALERT_DIALOG(d), "cancel");
  auto* data = new RemoveData{shared_from_this(), e->id};
  g_signal_connect_data(d, "response", G_CALLBACK(removeResponse), data,
                        [](gpointer p, GClosure*) { delete static_cast<RemoveData*>(p); }, G_CONNECT_DEFAULT);
  adw_dialog_present(d, window);
}

// ---- editing a book's details ----
struct EditData {
  std::shared_ptr<Library> lib;
  int64_t id;
  AdwDialog* dialog;
  GtkWidget *title, *author, *series, *number;
};

void editSave(GtkButton*, gpointer data) {
  EditData* d = static_cast<EditData*>(data);
  Library& lib = *d->lib;
  if (lib.closed) return;
  auto text = [](GtkWidget* row) { return tidy(gtk_editable_get_text(GTK_EDITABLE(row))); };
  std::string title = text(d->title), author = text(d->author), series = text(d->series), number = text(d->number);
  bool ok = true;
  if (title.empty()) {
    gtk_widget_add_css_class(d->title, "error");
    ok = false;
  }
  double index = 0;
  if (!number.empty()) {
    char* end = nullptr;
    index = g_ascii_strtod(number.c_str(), &end);
    if (end == number.c_str() || *end != '\0' || !(index > 0 && index < 100000)) {
      gtk_widget_add_css_class(d->number, "error");
      ok = false;
    }
  }
  if (!ok) return;
  if (lib.store->setLibraryDetails(d->id, title, author, series, index)) {
    lib.reload();
    lib.toast("Details saved");
  } else {
    lib.toast("Could not save the details.");
  }
  adw_dialog_close(d->dialog);
}

void Library::askEdit(const std::string& id) {
  const er::LibraryEntry* e = find(id.c_str());
  if (!e) return;
  AdwDialog* dlg = adw_dialog_new();
  adw_dialog_set_title(dlg, "Book Details");
  adw_dialog_set_content_width(dlg, 420);
  GtkWidget* group = adw_preferences_group_new();
  auto row = [&](const char* label, const std::string& value) {
    GtkWidget* r = adw_entry_row_new();
    adw_preferences_row_set_title(ADW_PREFERENCES_ROW(r), label);
    gtk_editable_set_text(GTK_EDITABLE(r), value.c_str());
    g_signal_connect(r, "changed", G_CALLBACK(+[](GtkEditable* w, gpointer) { gtk_widget_remove_css_class(GTK_WIDGET(w), "error"); }), nullptr);
    adw_preferences_group_add(ADW_PREFERENCES_GROUP(group), r);
    return r;
  };
  char n[32] = "";
  if (e->seriesIndex > 0) std::snprintf(n, sizeof n, "%g", e->seriesIndex);
  auto* d = new EditData{shared_from_this(), e->id, dlg, nullptr, nullptr, nullptr, nullptr};
  d->title = row("Title", e->title);
  d->author = row("Author", e->author);
  d->series = row("Series", e->series);
  d->number = row("Number in series", n);

  GtkWidget* cancel = gtk_button_new_with_label("Cancel");
  GtkWidget* save = gtk_button_new_with_label("Save");
  gtk_widget_add_css_class(save, "suggested-action");
  g_signal_connect_swapped(cancel, "clicked", G_CALLBACK(adw_dialog_close), dlg);
  g_signal_connect(save, "clicked", G_CALLBACK(editSave), d);
  GtkWidget* header = adw_header_bar_new();
  adw_header_bar_set_show_start_title_buttons(ADW_HEADER_BAR(header), FALSE);
  adw_header_bar_set_show_end_title_buttons(ADW_HEADER_BAR(header), FALSE);
  adw_header_bar_pack_start(ADW_HEADER_BAR(header), cancel);
  adw_header_bar_pack_end(ADW_HEADER_BAR(header), save);
  GtkWidget* note = gtk_label_new("These details are kept in Pagewren’s library. The book file is not changed.");
  gtk_label_set_wrap(GTK_LABEL(note), TRUE);
  gtk_label_set_xalign(GTK_LABEL(note), 0);
  gtk_widget_add_css_class(note, "dim-label");
  gtk_widget_add_css_class(note, "caption");
  GtkWidget* body = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
  gtk_widget_set_margin_top(body, 12);
  gtk_widget_set_margin_bottom(body, 18);
  gtk_widget_set_margin_start(body, 18);
  gtk_widget_set_margin_end(body, 18);
  gtk_box_append(GTK_BOX(body), group);
  gtk_box_append(GTK_BOX(body), note);
  GtkWidget* view = adw_toolbar_view_new();
  adw_toolbar_view_add_top_bar(ADW_TOOLBAR_VIEW(view), header);
  adw_toolbar_view_set_content(ADW_TOOLBAR_VIEW(view), body);
  adw_dialog_set_child(dlg, view);
  adw_dialog_set_default_widget(dlg, save);
  adw_dialog_set_focus(dlg, d->title);
  g_object_set_data_full(G_OBJECT(dlg), "edit", d, [](gpointer p) { delete static_cast<EditData*>(p); });
  adw_dialog_present(dlg, window);
}

// ---- cards (one per visible grid cell, recycled) ----
struct Card {
  Library* lib = nullptr;
  std::string id;  // entry id currently bound
  GtkWidget *picture, *placeholder, *title, *series, *author, *progress, *status, *menu;
  bool hovering = false;
  void syncMenu() {  // the "..." button shows on hover, while its menu is open, or when focused
    bool show = hovering || gtk_menu_button_get_active(GTK_MENU_BUTTON(menu)) || gtk_widget_has_focus(menu);
    gtk_widget_set_opacity(menu, show ? 1 : 0);
  }
};

void cardRemoveClicked(GtkButton* b, gpointer data) {
  Card* c = static_cast<Card*>(data);
  GtkWidget* pop = gtk_widget_get_ancestor(GTK_WIDGET(b), GTK_TYPE_POPOVER);
  if (pop) gtk_popover_popdown(GTK_POPOVER(pop));
  c->lib->askRemove(c->id);
}

void cardEditClicked(GtkButton* b, gpointer data) {
  Card* c = static_cast<Card*>(data);
  GtkWidget* pop = gtk_widget_get_ancestor(GTK_WIDGET(b), GTK_TYPE_POPOVER);
  if (pop) gtk_popover_popdown(GTK_POPOVER(pop));
  c->lib->askEdit(c->id);
}

void cardContextMenu(GtkGesture*, gpointer data) {
  gtk_menu_button_popup(GTK_MENU_BUTTON(static_cast<Card*>(data)->menu));
}

GtkWidget* makeCoverPlaceholder(const char* text, int maxWidthChars) {
  GtkWidget* lbl = gtk_label_new(text);
  gtk_label_set_wrap(GTK_LABEL(lbl), TRUE);
  gtk_label_set_wrap_mode(GTK_LABEL(lbl), PANGO_WRAP_WORD_CHAR);
  gtk_label_set_justify(GTK_LABEL(lbl), GTK_JUSTIFY_CENTER);
  gtk_label_set_lines(GTK_LABEL(lbl), 6);
  gtk_label_set_ellipsize(GTK_LABEL(lbl), PANGO_ELLIPSIZE_END);
  gtk_label_set_max_width_chars(GTK_LABEL(lbl), maxWidthChars);
  gtk_widget_add_css_class(lbl, "title-4");
  gtk_widget_add_css_class(lbl, "dim-label");
  return lbl;
}

void factorySetup(GtkSignalListItemFactory*, GtkListItem* item, gpointer lib) {
  Card* c = new Card;
  c->lib = static_cast<Library*>(lib);

  c->picture = gtk_picture_new();
  gtk_picture_set_content_fit(GTK_PICTURE(c->picture), GTK_CONTENT_FIT_CONTAIN);
  gtk_picture_set_can_shrink(GTK_PICTURE(c->picture), TRUE);
  c->placeholder = makeCoverPlaceholder("", 14);
  gtk_widget_set_margin_start(c->placeholder, 12);
  gtk_widget_set_margin_end(c->placeholder, 12);

  c->menu = gtk_menu_button_new();
  gtk_menu_button_set_icon_name(GTK_MENU_BUTTON(c->menu), "view-more-symbolic");
  gtk_widget_add_css_class(c->menu, "circular");
  gtk_widget_add_css_class(c->menu, "osd");
  gtk_widget_set_halign(c->menu, GTK_ALIGN_END);
  gtk_widget_set_valign(c->menu, GTK_ALIGN_START);
  gtk_widget_set_margin_top(c->menu, 6);
  gtk_widget_set_margin_end(c->menu, 6);
  gtk_widget_set_tooltip_text(c->menu, "Book options");
  GtkWidget* remove = gtk_button_new_with_label("Remove from Library…");
  gtk_widget_add_css_class(remove, "flat");
  g_signal_connect(remove, "clicked", G_CALLBACK(cardRemoveClicked), c);
  GtkWidget* edit = gtk_button_new_with_label("Edit Details…");
  gtk_widget_add_css_class(edit, "flat");
  g_signal_connect(edit, "clicked", G_CALLBACK(cardEditClicked), c);
  GtkWidget* menuBox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
  gtk_box_append(GTK_BOX(menuBox), edit);
  gtk_box_append(GTK_BOX(menuBox), remove);
  GtkWidget* pop = gtk_popover_new();
  gtk_popover_set_child(GTK_POPOVER(pop), menuBox);
  gtk_menu_button_set_popover(GTK_MENU_BUTTON(c->menu), pop);
  gtk_widget_set_opacity(c->menu, 0);
  g_signal_connect_swapped(c->menu, "notify::active", G_CALLBACK(+[](gpointer d) { static_cast<Card*>(d)->syncMenu(); }), c);
  GtkEventController* focus = gtk_event_controller_focus_new();
  g_signal_connect_swapped(focus, "enter", G_CALLBACK(+[](gpointer d) { static_cast<Card*>(d)->syncMenu(); }), c);
  g_signal_connect_swapped(focus, "leave", G_CALLBACK(+[](gpointer d) { static_cast<Card*>(d)->syncMenu(); }), c);
  gtk_widget_add_controller(c->menu, focus);

  // Every cover gets exactly the same height, whatever the image's own shape, so rows line up:
  // a scrolled window that never scrolls reports only its requested size, not the picture's own.
  GtkWidget* fixed = gtk_scrolled_window_new();
  gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(fixed), GTK_POLICY_NEVER, GTK_POLICY_NEVER);
  gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(fixed), c->picture);
  gtk_widget_set_size_request(fixed, kCoverW, kCoverH);
  gtk_widget_set_can_target(fixed, FALSE);  // so wheel and touch scrolling reach the grid
  GtkWidget* overlay = gtk_overlay_new();
  gtk_overlay_set_child(GTK_OVERLAY(overlay), fixed);
  gtk_overlay_add_overlay(GTK_OVERLAY(overlay), c->placeholder);
  gtk_overlay_add_overlay(GTK_OVERLAY(overlay), c->menu);
  gtk_widget_add_css_class(overlay, "card");
  gtk_widget_set_overflow(overlay, GTK_OVERFLOW_HIDDEN);

  c->title = gtk_label_new("");
  gtk_label_set_xalign(GTK_LABEL(c->title), 0);
  gtk_label_set_wrap(GTK_LABEL(c->title), TRUE);
  gtk_label_set_wrap_mode(GTK_LABEL(c->title), PANGO_WRAP_WORD_CHAR);
  gtk_label_set_lines(GTK_LABEL(c->title), 2);
  gtk_label_set_ellipsize(GTK_LABEL(c->title), PANGO_ELLIPSIZE_END);
  gtk_label_set_max_width_chars(GTK_LABEL(c->title), 18);
  gtk_widget_add_css_class(c->title, "heading");
  c->series = gtk_label_new("");
  gtk_label_set_xalign(GTK_LABEL(c->series), 0);
  gtk_label_set_ellipsize(GTK_LABEL(c->series), PANGO_ELLIPSIZE_END);
  gtk_label_set_max_width_chars(GTK_LABEL(c->series), 18);
  gtk_widget_add_css_class(c->series, "dim-label");
  gtk_widget_add_css_class(c->series, "caption");
  c->author = gtk_label_new("");
  gtk_label_set_xalign(GTK_LABEL(c->author), 0);
  gtk_label_set_ellipsize(GTK_LABEL(c->author), PANGO_ELLIPSIZE_END);
  gtk_label_set_max_width_chars(GTK_LABEL(c->author), 18);
  gtk_widget_add_css_class(c->author, "dim-label");
  gtk_widget_add_css_class(c->author, "caption");
  c->progress = gtk_progress_bar_new();
  c->status = gtk_label_new("");
  gtk_label_set_xalign(GTK_LABEL(c->status), 0);
  gtk_widget_add_css_class(c->status, "dim-label");
  gtk_widget_add_css_class(c->status, "caption");
  gtk_widget_add_css_class(c->status, "numeric");

  GtkWidget* box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
  gtk_widget_set_size_request(box, kCoverW, -1);
  gtk_widget_set_margin_top(box, 10);
  gtk_widget_set_margin_bottom(box, 10);
  gtk_widget_set_margin_start(box, 10);
  gtk_widget_set_margin_end(box, 10);
  gtk_box_append(GTK_BOX(box), overlay);
  gtk_box_append(GTK_BOX(box), c->title);
  gtk_box_append(GTK_BOX(box), c->series);
  gtk_box_append(GTK_BOX(box), c->author);
  gtk_box_append(GTK_BOX(box), c->progress);
  gtk_box_append(GTK_BOX(box), c->status);

  GtkEventController* motion = gtk_event_controller_motion_new();
  g_signal_connect_swapped(motion, "enter", G_CALLBACK(+[](gpointer d) { Card* k = static_cast<Card*>(d); k->hovering = true; k->syncMenu(); }), c);
  g_signal_connect_swapped(motion, "leave", G_CALLBACK(+[](gpointer d) { Card* k = static_cast<Card*>(d); k->hovering = false; k->syncMenu(); }), c);
  gtk_widget_add_controller(box, motion);

  // Right-click or long-press opens the same menu as the "..." button.
  GtkGesture* right = gtk_gesture_click_new();
  gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(right), GDK_BUTTON_SECONDARY);
  g_signal_connect(right, "pressed", G_CALLBACK(+[](GtkGestureClick* g, int, double, double, gpointer d) { cardContextMenu(GTK_GESTURE(g), d); }), c);
  gtk_widget_add_controller(box, GTK_EVENT_CONTROLLER(right));
  GtkGesture* hold = gtk_gesture_long_press_new();
  gtk_gesture_single_set_touch_only(GTK_GESTURE_SINGLE(hold), TRUE);
  g_signal_connect(hold, "pressed", G_CALLBACK(+[](GtkGestureLongPress* g, double, double, gpointer d) { cardContextMenu(GTK_GESTURE(g), d); }), c);
  gtk_widget_add_controller(box, GTK_EVENT_CONTROLLER(hold));

  g_object_set_data_full(G_OBJECT(box), "card", c, [](gpointer p) { delete static_cast<Card*>(p); });
  gtk_list_item_set_child(item, box);
}

Card* cardOf(GtkListItem* item) { return static_cast<Card*>(g_object_get_data(G_OBJECT(gtk_list_item_get_child(item)), "card")); }

void factoryBind(GtkSignalListItemFactory*, GtkListItem* item, gpointer) {
  Card* c = cardOf(item);
  const char* id = gtk_string_object_get_string(GTK_STRING_OBJECT(gtk_list_item_get_item(item)));
  const er::LibraryEntry* e = c->lib->find(id);
  if (!e) return;
  c->id = id;
  GdkTexture* tex = gdk_texture_new_from_filename(e->coverPath.c_str(), nullptr);  // null: no cover
  gtk_picture_set_paintable(GTK_PICTURE(c->picture), tex ? GDK_PAINTABLE(tex) : nullptr);
  if (tex) g_object_unref(tex);
  gtk_widget_set_visible(c->placeholder, tex == nullptr);
  gtk_label_set_text(GTK_LABEL(c->placeholder), e->title.c_str());
  gtk_label_set_text(GTK_LABEL(c->title), e->title.c_str());
  gtk_label_set_text(GTK_LABEL(c->author), e->author.c_str());
  gtk_widget_set_visible(c->author, !e->author.empty());
  std::string seriesText = seriesLabel(*e);
  gtk_label_set_text(GTK_LABEL(c->series), seriesText.c_str());
  gtk_widget_set_visible(c->series, !seriesText.empty());
  std::string tip = e->author.empty() ? e->title : e->title + "\n" + e->author;
  if (!seriesText.empty()) tip += "\n" + seriesText;
  gtk_widget_set_tooltip_text(gtk_list_item_get_child(item), tip.c_str());
  int pct = static_cast<int>(e->progress * 100 + 0.5);
  gtk_widget_set_visible(c->progress, e->started && pct < 100);
  gtk_progress_bar_set_fraction(GTK_PROGRESS_BAR(c->progress), e->progress);
  if (!e->started) gtk_label_set_text(GTK_LABEL(c->status), "New");
  else if (e->progress >= kFinishedAt) gtk_label_set_text(GTK_LABEL(c->status), "Finished");
  else gtk_label_set_text(GTK_LABEL(c->status), (std::to_string(pct) + "% read").c_str());
}

// Release the decoded cover as soon as the card scrolls out of view.
void factoryUnbind(GtkSignalListItemFactory*, GtkListItem* item, gpointer) {
  Card* c = cardOf(item);
  gtk_picture_set_paintable(GTK_PICTURE(c->picture), nullptr);
  c->id.clear();
  c->hovering = false;
  c->syncMenu();
}

// ---- continue reading ----
void openBook(Library* lib, const er::LibraryEntry& e) {
  if (std::filesystem::exists(e.path)) reader_window_open(lib->app, e.path, lib->store);
  else lib->toast("The file for “" + e.title + "” is missing. Remove it from the library and add it again.");
}

void shelfOpened(GtkButton* b, gpointer data) {
  Library* lib = static_cast<Library*>(data);
  const er::LibraryEntry* e = lib->find(static_cast<const char*>(g_object_get_data(G_OBJECT(b), "entry-id")));
  if (e) openBook(lib, *e);
}

// One book on the continue-reading row: cover (or its title), title and progress. Built fresh each time the row changes.
GtkWidget* shelfCard(Library* lib, const er::LibraryEntry& e) {
  GtkWidget* cover = nullptr;
  GdkTexture* tex = gdk_texture_new_from_filename(e.coverPath.c_str(), nullptr);
  if (tex) {
    cover = gtk_picture_new_for_paintable(GDK_PAINTABLE(tex));
    g_object_unref(tex);
    gtk_picture_set_content_fit(GTK_PICTURE(cover), GTK_CONTENT_FIT_CONTAIN);
    gtk_picture_set_can_shrink(GTK_PICTURE(cover), TRUE);
  } else {
    cover = makeCoverPlaceholder(e.title.c_str(), 12);
  }
  gtk_widget_set_size_request(cover, kShelfCoverW, kShelfCoverH);

  GtkWidget* title = gtk_label_new(e.title.c_str());
  gtk_label_set_xalign(GTK_LABEL(title), 0);
  gtk_label_set_ellipsize(GTK_LABEL(title), PANGO_ELLIPSIZE_END);
  gtk_label_set_max_width_chars(GTK_LABEL(title), 12);
  gtk_widget_add_css_class(title, "caption-heading");

  GtkWidget* bar = gtk_progress_bar_new();
  gtk_progress_bar_set_fraction(GTK_PROGRESS_BAR(bar), e.progress);

  GtkWidget* box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
  gtk_widget_set_size_request(box, kShelfCoverW, -1);
  gtk_box_append(GTK_BOX(box), cover);
  gtk_box_append(GTK_BOX(box), title);
  gtk_box_append(GTK_BOX(box), bar);

  GtkWidget* btn = gtk_button_new();
  gtk_button_set_child(GTK_BUTTON(btn), box);
  gtk_widget_add_css_class(btn, "flat");
  std::string tip = e.author.empty() ? e.title : e.title + "\n" + e.author;
  gtk_widget_set_tooltip_text(btn, tip.c_str());
  g_object_set_data_full(G_OBJECT(btn), "entry-id", g_strdup(std::to_string(e.id).c_str()), g_free);
  g_signal_connect(btn, "clicked", G_CALLBACK(shelfOpened), lib);
  return btn;
}

// ---- window actions ----
void gridActivated(GtkGridView*, guint pos, gpointer data) {
  Library* lib = static_cast<Library*>(data);
  GtkStringObject* o = GTK_STRING_OBJECT(g_list_model_get_item(G_LIST_MODEL(lib->ids), pos));
  if (!o) return;
  const er::LibraryEntry* e = lib->find(gtk_string_object_get_string(o));
  if (e) openBook(lib, *e);
  g_object_unref(o);
}

void filesChosen(GObject* src, GAsyncResult* res, gpointer data) {
  auto* sp = static_cast<std::shared_ptr<Library>*>(data);
  GListModel* files = gtk_file_dialog_open_multiple_finish(GTK_FILE_DIALOG(src), res, nullptr);  // null: cancelled
  if (files && !(*sp)->closed) {
    std::vector<std::string> paths;
    for (guint i = 0; i < g_list_model_get_n_items(files); ++i) {
      GFile* f = G_FILE(g_list_model_get_item(files, i));
      char* p = g_file_get_path(f);
      if (p) paths.push_back(p);
      g_free(p);
      g_object_unref(f);
    }
    (*sp)->addFiles(paths);
  }
  if (files) g_object_unref(files);
  delete sp;
}

void chooseFiles(Library* lib) {
  GtkFileDialog* dlg = gtk_file_dialog_new();
  gtk_file_dialog_set_title(dlg, "Add Books");
  GtkFileFilter* filter = gtk_file_filter_new();
  gtk_file_filter_set_name(filter, "E-books and comics (EPUB, MOBI, AZW3, CBZ)");
  for (const char* pat : {"*.epub", "*.mobi", "*.azw", "*.azw3", "*.prc", "*.cbz"}) gtk_file_filter_add_pattern(filter, pat);
  for (const char* mt : {"application/epub+zip", "application/x-mobipocket-ebook", "application/vnd.amazon.mobi8-ebook",
                         "application/vnd.amazon.ebook", "application/vnd.comicbook+zip", "application/x-cbz"})
    gtk_file_filter_add_mime_type(filter, mt);
  GListStore* filters = g_list_store_new(GTK_TYPE_FILE_FILTER);
  g_list_store_append(filters, filter);
  gtk_file_dialog_set_filters(dlg, G_LIST_MODEL(filters));
  gtk_file_dialog_set_default_filter(dlg, filter);
  g_object_unref(filter);
  g_object_unref(filters);
  gtk_file_dialog_open_multiple(dlg, GTK_WINDOW(lib->window), nullptr, filesChosen,
                                new std::shared_ptr<Library>(lib->shared_from_this()));
  g_object_unref(dlg);
}

gboolean dropped(GtkDropTarget*, const GValue* value, double, double, gpointer data) {
  Library* lib = static_cast<Library*>(data);
  if (!G_VALUE_HOLDS(value, GDK_TYPE_FILE_LIST)) return FALSE;
  std::vector<std::string> paths;
  for (GSList* l = gdk_file_list_get_files(static_cast<GdkFileList*>(g_value_get_boxed(value))); l; l = l->next) {
    char* p = g_file_get_path(G_FILE(l->data));
    if (p) paths.push_back(p);
    g_free(p);
  }
  if (paths.empty()) return FALSE;
  lib->addFiles(paths);
  return TRUE;
}

gboolean libraryKey(GtkEventControllerKey*, guint key, guint, GdkModifierType mods, gpointer data) {
  Library* lib = static_cast<Library*>(data);
  if (adw_application_window_get_visible_dialog(ADW_APPLICATION_WINDOW(lib->window))) return FALSE;
  if ((mods & GDK_CONTROL_MASK) && (key == GDK_KEY_o || key == GDK_KEY_O)) {
    chooseFiles(lib);
    return TRUE;
  }
  if ((mods & GDK_CONTROL_MASK) && key == GDK_KEY_comma) {
    preferences_show(lib->window, lib->store);
    return TRUE;
  }
  if ((mods & GDK_CONTROL_MASK) && (key == GDK_KEY_f || key == GDK_KEY_F)) {
    if (lib->entries.empty()) return TRUE;  // nothing to search yet
    gtk_search_bar_set_search_mode(GTK_SEARCH_BAR(lib->searchBar), TRUE);
    gtk_widget_grab_focus(lib->searchEntry);
    gtk_editable_select_region(GTK_EDITABLE(lib->searchEntry), 0, -1);
    return TRUE;
  }
  if (key == GDK_KEY_Delete || key == GDK_KEY_KP_Delete) {
    guint pos = gtk_single_selection_get_selected(lib->selection);
    if (pos == GTK_INVALID_LIST_POSITION) return FALSE;
    GtkStringObject* o = GTK_STRING_OBJECT(g_list_model_get_item(G_LIST_MODEL(lib->ids), pos));
    if (o) {
      lib->askRemove(gtk_string_object_get_string(o));
      g_object_unref(o);
    }
    return TRUE;
  }
  return FALSE;
}

GtkWidget* addButtonPage(Library* lib) {
  GtkWidget* page = adw_status_page_new();
  adw_status_page_set_icon_name(ADW_STATUS_PAGE(page), "folder-documents-symbolic");
  adw_status_page_set_title(ADW_STATUS_PAGE(page), "Your library is empty");
  adw_status_page_set_description(ADW_STATUS_PAGE(page), "Add EPUB, MOBI, AZW3 or CBZ files to start reading. You can also drop files here.");
  GtkWidget* b = gtk_button_new_with_label("Add Books…");
  gtk_widget_add_css_class(b, "suggested-action");
  gtk_widget_add_css_class(b, "pill");
  gtk_widget_set_halign(b, GTK_ALIGN_CENTER);
  g_signal_connect_swapped(b, "clicked", G_CALLBACK(+[](gpointer d) { chooseFiles(static_cast<Library*>(d)); }), lib);
  adw_status_page_set_child(ADW_STATUS_PAGE(page), b);
  return page;
}

void windowDestroyed(GtkWidget*, gpointer data) {
  static_cast<Library*>(data)->closed = true;
  g_window = nullptr;
}

}  // namespace

void library_add_and_open(GtkApplication* app, er::Store* store, const std::vector<std::string>& files) {
  library_window_show(app, store);
  auto* sp = static_cast<std::shared_ptr<Library>*>(g_object_get_data(G_OBJECT(g_window), "library"));
  if (!sp) return;
  for (auto& f : files) (*sp)->openAfter.insert(f);
  (*sp)->addFiles(files);
}

bool library_window_hide() {
  if (!g_window || !gtk_widget_get_visible(g_window)) return false;
  gtk_widget_set_visible(g_window, FALSE);
  return true;
}

void library_window_restore() {
  if (g_window && !gtk_widget_get_visible(g_window)) gtk_window_present(GTK_WINDOW(g_window));
}

void library_window_show(GtkApplication* app, er::Store* store) {
  if (g_window) {
    gtk_window_present(GTK_WINDOW(g_window));
    return;
  }
  auto lib = std::make_shared<Library>();
  lib->app = app;
  lib->store = store;
  lib->window = adw_application_window_new(app);
  gtk_window_set_default_size(GTK_WINDOW(lib->window), 960, 720);
  gtk_window_set_title(GTK_WINDOW(lib->window), "Pagewren");

  // Model and grid.
  lib->ids = gtk_string_list_new(nullptr);
  lib->selection = gtk_single_selection_new(G_LIST_MODEL(g_object_ref(lib->ids)));
  gtk_single_selection_set_autoselect(lib->selection, FALSE);
  gtk_single_selection_set_can_unselect(lib->selection, TRUE);
  GtkListItemFactory* factory = gtk_signal_list_item_factory_new();
  g_signal_connect(factory, "setup", G_CALLBACK(factorySetup), lib.get());
  g_signal_connect(factory, "bind", G_CALLBACK(factoryBind), lib.get());
  g_signal_connect(factory, "unbind", G_CALLBACK(factoryUnbind), lib.get());
  lib->grid = gtk_grid_view_new(GTK_SELECTION_MODEL(lib->selection), factory);
  gtk_grid_view_set_min_columns(GTK_GRID_VIEW(lib->grid), 2);
  gtk_grid_view_set_max_columns(GTK_GRID_VIEW(lib->grid), 12);
  gtk_grid_view_set_single_click_activate(GTK_GRID_VIEW(lib->grid), TRUE);
  g_signal_connect(lib->grid, "activate", G_CALLBACK(gridActivated), lib.get());
  GtkWidget* scroller = gtk_scrolled_window_new();
  gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroller), lib->grid);
  gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroller), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);

  lib->stack = gtk_stack_new();
  gtk_stack_add_named(GTK_STACK(lib->stack), addButtonPage(lib.get()), "empty");
  gtk_stack_add_named(GTK_STACK(lib->stack), scroller, "grid");
  GtkWidget* noMatch = adw_status_page_new();
  adw_status_page_set_icon_name(ADW_STATUS_PAGE(noMatch), "system-search-symbolic");
  adw_status_page_set_title(ADW_STATUS_PAGE(noMatch), "No matching books");
  adw_status_page_set_description(ADW_STATUS_PAGE(noMatch), "Search by title or author, or change the status filter. Clear the search to see the whole library.");
  gtk_stack_add_named(GTK_STACK(lib->stack), noMatch, "nomatch");

  // Header: add button and an import spinner that exists only while importing.
  GtkWidget* header = adw_header_bar_new();
  adw_header_bar_set_title_widget(ADW_HEADER_BAR(header), adw_window_title_new("Library", ""));
  GtkWidget* add = gtk_button_new_from_icon_name("list-add-symbolic");
  gtk_widget_set_tooltip_text(add, "Add Books (Ctrl+O)");
  g_signal_connect_swapped(add, "clicked", G_CALLBACK(+[](gpointer d) { chooseFiles(static_cast<Library*>(d)); }), lib.get());
  adw_header_bar_pack_start(ADW_HEADER_BAR(header), add);
  GtkWidget* prefsButton = gtk_button_new_from_icon_name("preferences-system-symbolic");
  gtk_widget_set_tooltip_text(prefsButton, "Preferences (Ctrl+,)");
  g_signal_connect_swapped(prefsButton, "clicked", G_CALLBACK(+[](gpointer d) {
    Library* l = static_cast<Library*>(d);
    preferences_show(l->window, l->store);
  }), lib.get());
  adw_header_bar_pack_end(ADW_HEADER_BAR(header), prefsButton);
  GtkWidget* statsButton = gtk_button_new_with_label("Statistics");
  gtk_widget_set_tooltip_text(statsButton, "Reading statistics");
  g_signal_connect_swapped(statsButton, "clicked", G_CALLBACK(+[](gpointer d) {
    Library* l = static_cast<Library*>(d);
    statistics_show(l->window, l->store);
  }), lib.get());
  adw_header_bar_pack_end(ADW_HEADER_BAR(header), statsButton);
  lib->findButton = gtk_toggle_button_new();
  gtk_button_set_icon_name(GTK_BUTTON(lib->findButton), "system-search-symbolic");
  gtk_widget_set_tooltip_text(lib->findButton, "Find a book (Ctrl+F)");
  adw_header_bar_pack_end(ADW_HEADER_BAR(header), lib->findButton);
  lib->spinner = gtk_spinner_new();
  gtk_widget_set_visible(lib->spinner, FALSE);
  gtk_widget_set_tooltip_text(lib->spinner, "Adding books…");
  adw_header_bar_pack_end(ADW_HEADER_BAR(header), lib->spinner);

  // Continue reading: a row above the grid. Its title and row are hidden until there is a book to show.
  lib->shelf = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
  GtkWidget* shelfTitle = gtk_label_new("Continue reading");
  gtk_label_set_xalign(GTK_LABEL(shelfTitle), 0);
  gtk_widget_add_css_class(shelfTitle, "heading");
  gtk_widget_set_margin_start(shelfTitle, 12);
  gtk_widget_set_margin_top(shelfTitle, 12);
  gtk_box_append(GTK_BOX(lib->shelf), shelfTitle);
  GtkWidget* shelfScroll = gtk_scrolled_window_new();
  gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(shelfScroll), GTK_POLICY_AUTOMATIC, GTK_POLICY_NEVER);
  lib->shelfRow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
  gtk_widget_set_margin_start(lib->shelfRow, 12);
  gtk_widget_set_margin_end(lib->shelfRow, 12);
  gtk_widget_set_margin_bottom(lib->shelfRow, 6);
  gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(shelfScroll), lib->shelfRow);
  gtk_box_append(GTK_BOX(lib->shelf), shelfScroll);
  gtk_widget_set_visible(lib->shelf, FALSE);

  lib->toasts = adw_toast_overlay_new();
  gtk_widget_set_hexpand(lib->stack, TRUE);
  gtk_widget_set_vexpand(lib->stack, TRUE);
  GtkWidget* body = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
  gtk_box_append(GTK_BOX(body), lib->shelf);
  gtk_box_append(GTK_BOX(body), lib->stack);
  adw_toast_overlay_set_child(ADW_TOAST_OVERLAY(lib->toasts), body);
  GtkWidget* view = adw_toolbar_view_new();
  adw_toolbar_view_add_top_bar(ADW_TOOLBAR_VIEW(view), header);
  // The search bar sits under the header and opens with Ctrl+F or the magnifier button.
  lib->searchEntry = gtk_search_entry_new();
  gtk_search_entry_set_placeholder_text(GTK_SEARCH_ENTRY(lib->searchEntry), "Title, author or series");
  lib->searchBar = gtk_search_bar_new();
  // The status and sort drop-downs sit beside the search entry, in the same bar.
  static const char* const kStatusNames[] = {"All books", "New", "In progress", "Finished", nullptr};
  static const char* const kSortNames[] = {"Recently read", "Title", "Author", "Series", "Date added", "Progress", nullptr};
  lib->statusDrop = gtk_drop_down_new_from_strings(kStatusNames);
  gtk_widget_set_tooltip_text(lib->statusDrop, "Show books by reading status");
  lib->sortDrop = gtk_drop_down_new_from_strings(kSortNames);
  gtk_widget_set_tooltip_text(lib->sortDrop, "Sort the books");
  g_signal_connect(lib->statusDrop, "notify::selected", G_CALLBACK(+[](GObject* o, GParamSpec*, gpointer d) {
    Library* l = static_cast<Library*>(d);
    l->status = static_cast<StatusFilter>(gtk_drop_down_get_selected(GTK_DROP_DOWN(o)));
    if (!l->resettingSearch) l->reload();
  }), lib.get());
  g_signal_connect(lib->sortDrop, "notify::selected", G_CALLBACK(+[](GObject* o, GParamSpec*, gpointer d) {
    Library* l = static_cast<Library*>(d);
    l->order = static_cast<SortOrder>(gtk_drop_down_get_selected(GTK_DROP_DOWN(o)));
    l->reload();
  }), lib.get());
  GtkWidget* row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
  gtk_widget_set_margin_start(row, 12);
  gtk_widget_set_margin_end(row, 12);
  gtk_widget_set_margin_top(row, 6);
  gtk_widget_set_margin_bottom(row, 6);
  gtk_widget_set_hexpand(lib->searchEntry, TRUE);
  gtk_box_append(GTK_BOX(row), lib->searchEntry);
  gtk_box_append(GTK_BOX(row), lib->statusDrop);
  gtk_box_append(GTK_BOX(row), lib->sortDrop);
  gtk_search_bar_set_child(GTK_SEARCH_BAR(lib->searchBar), row);
  gtk_search_bar_connect_entry(GTK_SEARCH_BAR(lib->searchBar), GTK_EDITABLE(lib->searchEntry));
  g_object_bind_property(lib->findButton, "active", lib->searchBar, "search-mode-enabled",
                         static_cast<GBindingFlags>(G_BINDING_BIDIRECTIONAL | G_BINDING_SYNC_CREATE));
  g_signal_connect(lib->searchBar, "notify::search-mode-enabled", G_CALLBACK(+[](GObject* bar, GParamSpec*, gpointer d) {
    // Closing the bar clears the search and the status filter, so the whole library shows again. The
    // sort order stays.
    Library* l = static_cast<Library*>(d);
    if (gtk_search_bar_get_search_mode(GTK_SEARCH_BAR(bar))) return;
    l->resettingSearch = true;
    gtk_editable_set_text(GTK_EDITABLE(l->searchEntry), "");
    if (l->status != StatusFilter::All) gtk_drop_down_set_selected(GTK_DROP_DOWN(l->statusDrop), 0);
    l->resettingSearch = false;
    l->reload();
  }), lib.get());
  g_signal_connect(lib->searchEntry, "search-changed", G_CALLBACK(+[](GtkSearchEntry* e, gpointer d) {
    Library* l = static_cast<Library*>(d);
    l->query = searchWords(gtk_editable_get_text(GTK_EDITABLE(e)));
    if (!l->resettingSearch) l->reload();
  }), lib.get());
  g_signal_connect(lib->searchEntry, "activate", G_CALLBACK(+[](GtkSearchEntry*, gpointer d) {
    // Enter moves to the first match so the arrow keys and Enter open it.
    Library* l = static_cast<Library*>(d);
    if (g_list_model_get_n_items(G_LIST_MODEL(l->ids)) == 0) return;
    gtk_single_selection_set_selected(l->selection, 0);
    gtk_widget_grab_focus(l->grid);
  }), lib.get());
  adw_toolbar_view_add_top_bar(ADW_TOOLBAR_VIEW(view), lib->searchBar);
  adw_toolbar_view_add_top_bar(ADW_TOOLBAR_VIEW(view), updater_banner_new(GTK_WINDOW(lib->window), lib->store));
  adw_toolbar_view_set_content(ADW_TOOLBAR_VIEW(view), lib->toasts);
  adw_application_window_set_content(ADW_APPLICATION_WINDOW(lib->window), view);

  GtkDropTarget* drop = gtk_drop_target_new(GDK_TYPE_FILE_LIST, GDK_ACTION_COPY);
  g_signal_connect(drop, "drop", G_CALLBACK(dropped), lib.get());
  gtk_widget_add_controller(lib->toasts, GTK_EVENT_CONTROLLER(drop));

  GtkEventController* keys = gtk_event_controller_key_new();
  g_signal_connect(keys, "key-pressed", G_CALLBACK(libraryKey), lib.get());
  gtk_widget_add_controller(lib->window, keys);

  // Progress changes while the user reads in another window: refresh when this one regains focus.
  g_signal_connect_swapped(lib->window, "notify::is-active", G_CALLBACK(+[](gpointer d) {
    Library* l = static_cast<Library*>(d);
    if (!l->closed && gtk_window_is_active(GTK_WINDOW(l->window))) l->refresh();
  }), lib.get());

  g_object_set_data_full(G_OBJECT(lib->window), "library", new std::shared_ptr<Library>(lib),
                         [](gpointer p) { delete static_cast<std::shared_ptr<Library>*>(p); });
  g_signal_connect(lib->window, "destroy", G_CALLBACK(windowDestroyed), lib.get());

  lib->reload();
  g_window = lib->window;
  gtk_window_present(GTK_WINDOW(lib->window));
  if (!lib->entries.empty()) gtk_widget_grab_focus(lib->grid);
}
