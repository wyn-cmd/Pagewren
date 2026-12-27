// SPDX-License-Identifier: GPL-3.0-or-later
#include "reader.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "base/event_loop.h"
#include "base/timer.h"
#include "dict.h"
#include "engine.h"
#include "export.h"
#include "library.h"
#include "pageview.h"
#include "prefs.h"
#include "statistics.h"
#include "store.h"
#include "ui/button.h"
#include "ui/clipboard.h"
#include "ui/dialog_window.h"
#include "ui/file_chooser.h"
#include "ui/header_button.h"
#include "ui/keys.h"
#include "ui/label.h"
#include "ui/menu.h"
#include "ui/painter.h"
#include "ui/scroll_view.h"
#include "ui/search_field.h"
#include "ui/segmented_control.h"
#include "ui/text_field.h"
#include "ui/theme.h"
#include "ui/toast.h"
#include "ui/view.h"
#include "ui/window.h"
#include "ui/window_header.h"

namespace ui = cutefish::ui;
namespace fs = std::filesystem;

namespace {

constexpr int kMaxOpenBooks = 12;

int effectiveTheme(int bookTheme) {
  return bookTheme >= 0 ? bookTheme : prefs().theme;
}

bool wantsSpread(double viewW) {
  int mode = prefs().pageLayout;
  if (mode == 1) return false;
  if (mode == 2) return viewW >= 1000.0;
  return viewW >= 1400.0;
}

er::Dictionaries& dict() {
  static er::Dictionaries d;
  return d;
}

class ListRowButton : public ui::View {
 public:
  ListRowButton(std::string title, std::string sub = "", int indent = 0, std::function<void()> onClick = {},
                std::function<void()> onDelete = {})
      : m_indent(indent), m_onClick(std::move(onClick)), m_onDelete(std::move(onDelete)) {
    m_title = addChild<ui::Label>(std::move(title));
    m_title->setFontSize(13);
    m_title->setElide(ui::Label::Elide::Right);
    if (!sub.empty()) {
      m_sub = addChild<ui::Label>(std::move(sub));
      m_sub->setFontSize(11);
      m_sub->setColor(ui::ColorId::DisabledText);
      m_sub->setElide(ui::Label::Elide::Right);
    }
    if (m_onDelete) {
      m_del = addChild<ui::HeaderButton>("close", 22);
      m_del->setToolTip("Delete");
      m_del->onClicked = [this] {
        if (m_onDelete) m_onDelete();
      };
    }
  }

  ui::SizeF sizeHint() const override { return {260, m_sub ? 44.0 : 32.0}; }
  bool acceptsPointer() const override { return true; }

 protected:
  void pointerEnter() override {
    m_hovered = true;
    requestPaint();
  }
  void pointerLeave() override {
    m_hovered = false;
    requestPaint();
  }
  void pointerRelease(const ui::PointerEvent& ev) override {
    if (ev.button == ui::MouseButton::Left && m_onClick) m_onClick();
  }
  void paint(ui::Painter& p) override {
    if (m_hovered) p.fillRoundedRect(localRect(), 6, ui::Theme::current().alternateBackground);
  }
  void layout() override {
    double w = geometry().width;
    double h = geometry().height;
    double left = 10 + m_indent * 12;
    double right = m_del ? 30 : 8;
    if (m_del) m_del->setGeometry({w - 26, (h - 22) * 0.5, 22, 22});
    if (m_sub) {
      m_title->setGeometry({left, 5, std::max(0.0, w - left - right), 18});
      m_sub->setGeometry({left, 23, std::max(0.0, w - left - right), 16});
    } else {
      m_title->setGeometry({left, 0, std::max(0.0, w - left - right), h});
      m_title->setVerticallyCentered(true);
    }
  }

 private:
  int m_indent = 0;
  std::function<void()> m_onClick;
  std::function<void()> m_onDelete;
  ui::Label* m_title = nullptr;
  ui::Label* m_sub = nullptr;
  ui::HeaderButton* m_del = nullptr;
  bool m_hovered = false;
};

class VerticalList : public ui::View {
 public:
  void clearRows() {
    while (!children().empty()) takeChild(children().back().get());
    m_rows.clear();
    requestLayout();
  }

  template <typename T, typename... Args>
  T* addRow(Args&&... args) {
    T* r = addChild<T>(std::forward<Args>(args)...);
    m_rows.push_back(r);
    requestLayout();
    return r;
  }

  double heightForWidth(double) const override {
    double y = 8;
    for (auto* r : m_rows) y += r->sizeHint().height + 2;
    return y + 8;
  }

  ui::SizeF sizeHint() const override { return {280, heightForWidth(280)}; }

 protected:
  void layout() override {
    double w = geometry().width;
    double y = 8;
    for (auto* r : m_rows) {
      double rh = r->sizeHint().height;
      r->setGeometry({6, y, std::max(0.0, w - 12), rh});
      y += rh + 2;
    }
  }

 private:
  std::vector<ui::View*> m_rows;
};

struct Reader {
  er::Store* store = nullptr;
  std::string path;
  std::string bookTitle;
  std::string bookAuthor;
  er::Engine engine;
  bool ready = false;
  bool closed = false;

  int fontPx = 22;
  int bookTheme = -1;  // -1: follow app prefs
  bool spread = false;
  bool sidebarOpen = false;
  int sidebarTab = 0;
  bool findOpen = false;
  std::string findQuery;
  std::optional<er::TextRange> currentMatch;
  std::optional<er::TextRange> selection;
  std::vector<std::string> history;
  std::vector<er::TocEntry> toc;
  std::vector<er::Bookmark> bookmarks;
  std::vector<er::Highlight> highlights;
  bool sidebarBuilt = false;

  std::optional<int64_t> sessionId;
  int pendingSeconds = 0;
  int pendingPages = 0;
  cutefish::base::Timer sessionTimer;

  std::unique_ptr<ui::Window> window;
  std::unique_ptr<ui::Toast> toast;
  std::unique_ptr<ui::Menu> contextMenu;
  std::unique_ptr<ui::Menu> themeMenu;
  std::unique_ptr<ui::Menu> mainMenu;
  std::unique_ptr<ui::DialogWindow> dialog;
  std::unique_ptr<ui::FileChooser> saveChooser;

  ui::WindowHeader* header = nullptr;
  ui::HeaderButton* sidebarBtn = nullptr;
  ui::HeaderButton* backBtn = nullptr;
  ui::HeaderButton* bmBtn = nullptr;
  ui::HeaderButton* findBtn = nullptr;
  ui::HeaderButton* themeBtn = nullptr;
  ui::HeaderButton* fullBtn = nullptr;
  ui::HeaderButton* menuBtn = nullptr;
  ui::Button* pageBtn = nullptr;
  ui::Label* titleLabel = nullptr;

  ui::View* findBar = nullptr;
  ui::SearchField* findField = nullptr;
  ui::Button* findPrev = nullptr;
  ui::Button* findNext = nullptr;
  ui::HeaderButton* findClose = nullptr;

  ui::View* sidebar = nullptr;
  ui::TabBar* tabs = nullptr;
  ui::ScrollView* sideScroll = nullptr;
  VerticalList* sideList = nullptr;
  ui::Button* exportBtn = nullptr;

  PageView* pageView = nullptr;
  ui::Label* loadingLabel = nullptr;
};

std::vector<std::unique_ptr<Reader>>& readers() {
  static std::vector<std::unique_ptr<Reader>> list;
  return list;
}

void renderCurrent(Reader* r, int dir = 0, bool animate = false);
void applySettings(Reader* r);
void rebuildSidebar(Reader* r);
void updateHeader(Reader* r);
void saveState(Reader* r);
void showJumpDialog(Reader* r);
void showNoteDialog(Reader* r, const er::Highlight& hl);
void showDefineDialog(Reader* r, const std::string& word);
void showFootnoteDialog(Reader* r, const std::string& title, const std::string& text);
void exportNotes(Reader* r);

std::string currentChapter(Reader* r, int page) {
  std::string ch;
  for (const auto& t : r->toc) {
    if (t.page <= page) ch = t.title;
    else break;
  }
  return ch;
}

void flushSession(Reader* r) {
  if (!r->store || !r->ready || (r->pendingSeconds <= 0 && r->pendingPages <= 0)) return;
  auto sid = r->store->recordReading(r->sessionId, r->path, int64_t(std::time(nullptr)), r->pendingSeconds,
                                     r->pendingPages);
  if (sid) r->sessionId = *sid;
  r->pendingSeconds = 0;
  r->pendingPages = 0;
}

void saveState(Reader* r) {
  if (!r->store || !r->ready) return;
  int total = std::max(1, r->engine.pageCount());
  int cur = r->engine.currentPage();
  double prog = std::clamp(double(cur + 1) / double(total), 0.0, 1.0);
  r->store->saveBookState(r->path, {r->engine.position(), prog});
  if (prog >= 0.99) r->store->markFinished(r->path, int64_t(std::time(nullptr)));
}

void updateHeader(Reader* r) {
  if (!r->ready) {
    if (r->pageBtn) r->pageBtn->setText("...");
    return;
  }
  int cur = r->engine.currentPage();
  int total = std::max(1, r->engine.pageCount());
  char buf[64];
  if (r->spread && cur + 2 <= total) std::snprintf(buf, sizeof buf, "%d-%d / %d", cur + 1, cur + 2, total);
  else std::snprintf(buf, sizeof buf, "%d / %d", cur + 1, total);
  if (r->pageBtn) r->pageBtn->setText(buf);
  if (r->titleLabel) r->titleLabel->setText(r->bookTitle.empty() ? fs::path(r->path).stem().string() : r->bookTitle);
  if (r->backBtn) r->backBtn->setEnabled(!r->history.empty());
  if (r->fullBtn) r->fullBtn->setGlyph(r->window && r->window->states().fullScreen ? "view-restore" : "view-fullscreen", 15);
}

void updateOverlays(Reader* r) {
  if (!r->ready || !r->pageView) return;
  std::vector<HighlightOverlay> overlays;
  for (const auto& h : r->highlights) {
    auto rects = r->engine.rangeRects(h.start, h.end);
    if (!rects.empty()) overlays.push_back({h.id, h.color, std::move(rects)});
  }
  r->pageView->setHighlights(std::move(overlays));

  if (r->currentMatch) r->pageView->setSearchRects(r->engine.rangeRects(r->currentMatch->start, r->currentMatch->end));
  else r->pageView->setSearchRects({});

  if (r->selection) r->pageView->setSelectionRects(r->engine.rangeRects(r->selection->start, r->selection->end));
  else r->pageView->setSelectionRects({});

  int cur = r->engine.currentPage();
  bool bmLeft = false, bmRight = false;
  for (const auto& b : r->bookmarks) {
    int p = r->engine.pageOfPosition(b.position);
    if (p == cur) bmLeft = true;
    else if (r->spread && p == cur + 1) bmRight = true;
  }
  r->pageView->setBookmarked(bmLeft, bmRight);
}

void renderCurrent(Reader* r, int dir, bool animate) {
  if (!r->ready || !r->pageView) return;
  er::PageImage img;
  r->engine.render(img);
  r->pageView->setSpread(r->spread);
  r->pageView->setBorderless(r->engine.isImageOnly());
  ThemeColors c = prefs_theme_colors_for(effectiveTheme(r->bookTheme));
  r->pageView->setBackgroundColor(c.background);
  r->pageView->setPage(img, dir, animate);
  updateOverlays(r);
  updateHeader(r);
}

void stepPage(Reader* r, int dir) {
  if (!r->ready) return;
  r->selection.reset();
  bool moved = dir > 0 ? r->engine.nextPage() : r->engine.prevPage();
  if (moved) {
    ++r->pendingPages;
    renderCurrent(r, dir, true);
    saveState(r);
  }
}

void toggleBookmark(Reader* r) {
  if (!r->ready || !r->store) return;
  int cur = r->engine.currentPage();
  for (const auto& b : r->bookmarks) {
    int p = r->engine.pageOfPosition(b.position);
    if (p == cur || (r->spread && p == cur + 1)) {
      r->store->removeBookmark(b.id);
      r->bookmarks = r->store->bookmarks(r->path);
      updateOverlays(r);
      rebuildSidebar(r);
      if (r->toast) r->toast->show("Bookmark removed", ui::Toast::Short);
      return;
    }
  }
  r->store->addBookmark(r->path, r->engine.position(), currentChapter(r, cur), r->engine.pageSnippet(80));
  r->bookmarks = r->store->bookmarks(r->path);
  updateOverlays(r);
  rebuildSidebar(r);
  if (r->toast) r->toast->show("Bookmark added", ui::Toast::Short);
}

void runFind(Reader* r, bool forward) {
  if (!r->ready || r->findQuery.empty()) {
    r->currentMatch.reset();
    updateOverlays(r);
    return;
  }
  std::string from = "";
  if (r->currentMatch) from = forward ? r->currentMatch->end : r->currentMatch->start;
  er::TextRange match;
  if (r->engine.findText(r->findQuery, from, forward, true, match)) {
    r->currentMatch = match;
    int p = r->engine.pageOfRange(match.start, match.end);
    if (p >= 0) r->engine.goToPage(p);
    renderCurrent(r, 0, false);
    saveState(r);
  } else if (r->toast) {
    r->toast->show("No more matches", ui::Toast::Short);
  }
}

void applySettings(Reader* r) {
  if (!r->ready || !r->pageView) return;
  double scale = r->window ? r->window->scale() : 1.0;
  if (scale <= 0) scale = 1.0;
  double lw = std::max(200.0, r->pageView->geometry().width);
  double lh = std::max(200.0, r->pageView->geometry().height);
  r->spread = wantsSpread(lw);
  ThemeColors c = prefs_theme_colors_for(effectiveTheme(r->bookTheme));
  er::EngineSettings es;
  es.fontFamily = prefs_font_family(prefs().fontChoice);
  es.fontSizePx = int(std::lround(r->fontPx * scale));
  es.marginPx = int(std::lround(prefs().margin * scale));
  es.textColor = c.text;
  es.backgroundColor = c.background;
  es.lineSpacingPct = prefs().lineSpacing;
  es.justify = prefs().justify;
  es.spread = r->spread;
  es.hyphenate = prefs().hyphenate;
  int nw = int(std::lround(lw * scale));
  int nh = int(std::lround(lh * scale));
  r->engine.apply(nw, nh, es);
  r->toc = r->engine.toc();
  renderCurrent(r, 0, false);
  if (r->sidebarOpen || !r->sidebarBuilt) {
    rebuildSidebar(r);
    r->sidebarBuilt = true;
  }
}

void rebuildSidebar(Reader* r) {
  if (!r->sideList || !r->ready) return;
  r->sideList->clearRows();
  if (r->exportBtn) r->exportBtn->setVisible(r->sidebarTab == 2 && !r->highlights.empty());

  if (r->sidebarTab == 0) {
    if (r->toc.empty()) {
      r->sideList->addRow<ListRowButton>("No table of contents");
      return;
    }
    for (const auto& t : r->toc) {
      std::string pg = std::to_string(t.page + 1);
      r->sideList->addRow<ListRowButton>(t.title, "Page " + pg, std::min(t.level, 4), [r, pos = t.position] {
        r->history.push_back(r->engine.position());
        r->engine.goToPosition(pos);
        renderCurrent(r, 0, false);
        saveState(r);
      });
    }
  } else if (r->sidebarTab == 1) {
    if (r->bookmarks.empty()) {
      r->sideList->addRow<ListRowButton>("No bookmarks yet");
      return;
    }
    for (const auto& b : r->bookmarks) {
      int p = r->engine.pageOfPosition(b.position);
      std::string label = b.chapter.empty() ? b.snippet : b.chapter;
      if (label.empty()) label = "Bookmark";
      std::string sub = "Page " + std::to_string(std::max(1, p + 1));
      r->sideList->addRow<ListRowButton>(
          label, sub, 0,
          [r, pos = b.position] {
            r->history.push_back(r->engine.position());
            r->engine.goToPosition(pos);
            renderCurrent(r, 0, false);
            saveState(r);
          },
          [r, id = b.id] {
            if (r->store) r->store->removeBookmark(id);
            r->bookmarks = r->store->bookmarks(r->path);
            updateOverlays(r);
            auto loop = cutefish::base::EventLoop::current() ? cutefish::base::EventLoop::current()->handle()
                                                             : cutefish::base::LoopHandle{};
            loop.post([r] { if (!r->closed) rebuildSidebar(r); });
          });
    }
  } else {
    if (r->highlights.empty()) {
      r->sideList->addRow<ListRowButton>("No highlights or notes");
      return;
    }
    for (const auto& h : r->highlights) {
      std::string sub = h.note.empty() ? h.chapter : h.note;
      r->sideList->addRow<ListRowButton>(
          h.text, sub, 0,
          [r, h] {
            int p = r->engine.pageOfRange(h.start, h.end);
            if (p >= 0) {
              r->history.push_back(r->engine.position());
              r->engine.goToPage(p);
              renderCurrent(r, 0, false);
            }
            showNoteDialog(r, h);
          },
          [r, id = h.id] {
            if (r->store) r->store->removeHighlight(id);
            r->highlights = r->store->highlights(r->path);
            updateOverlays(r);
            auto loop = cutefish::base::EventLoop::current() ? cutefish::base::EventLoop::current()->handle()
                                                             : cutefish::base::LoopHandle{};
            loop.post([r] { if (!r->closed) rebuildSidebar(r); });
          });
    }
  }
}

void exportNotes(Reader* r) {
  if (!r->window || r->highlights.empty()) return;
  r->saveChooser = std::make_unique<ui::FileChooser>(r->window.get());
  r->saveChooser->setMode(ui::FileChooser::Mode::SaveFile);
  r->saveChooser->setTitle("Export highlights as Markdown");
  r->saveChooser->setCurrentFile(er::highlightsFileName(r->bookTitle));
  r->saveChooser->onAccepted = [r](const std::vector<std::string>& paths, const std::string&) {
    if (!paths.empty()) {
      std::vector<er::ExportItem> items;
      for (const auto& h : r->highlights) items.push_back({h.chapter, h.text, h.note});
      std::string md = er::highlightsMarkdown(r->bookTitle, r->bookAuthor, items);
      std::ofstream out(paths[0], std::ios::binary);
      out << md;
      if (r->toast) r->toast->show("Exported highlights", ui::Toast::Short);
    }
    r->saveChooser.reset();
  };
  r->saveChooser->onRejected = [r] { r->saveChooser.reset(); };
  r->saveChooser->open();
}

void showJumpDialog(Reader* r) {
  class JumpView : public ui::View {
   public:
    explicit JumpView(Reader* reader) : m_r(reader) {
      int total = std::max(1, reader->engine.pageCount());
      m_lbl = addChild<ui::Label>("Page (1-" + std::to_string(total) + ") or percentage (e.g. 42%)");
      m_field = addChild<ui::TextField>(std::to_string(reader->engine.currentPage() + 1));
      m_field->onAccepted = [this] { apply(); };
      m_ok = addChild<ui::DialogButton>("Go", true);
      m_ok->onClicked = [this] { apply(); };
      m_cancel = addChild<ui::DialogButton>("Cancel", false);
      m_cancel->onClicked = [this] { m_r->dialog.reset(); };
    }
    ui::SizeF sizeHint() const override { return {300, 110}; }

   protected:
    void layout() override {
      double w = geometry().width;
      m_lbl->setGeometry({0, 0, w, 18});
      m_field->setGeometry({0, 24, w, 34});
      m_cancel->setGeometry({w - 168, 70, 80, 34});
      m_ok->setGeometry({w - 80, 70, 80, 34});
    }

   private:
    void apply() {
      std::string t = m_field->text();
      if (!t.empty()) {
        int total = std::max(1, m_r->engine.pageCount());
        if (t.back() == '%') {
          double pct = std::strtod(t.c_str(), nullptr);
          int pg = int(std::lround((std::clamp(pct, 0.0, 100.0) / 100.0) * double(total - 1)));
          m_r->engine.goToPage(pg);
        } else {
          int pg = int(std::strtol(t.c_str(), nullptr, 10)) - 1;
          m_r->engine.goToPage(std::clamp(pg, 0, total - 1));
        }
        renderCurrent(m_r, 0, false);
        saveState(m_r);
      }
      m_r->dialog.reset();
    }
    Reader* m_r;
    ui::Label* m_lbl = nullptr;
    ui::TextField* m_field = nullptr;
    ui::DialogButton* m_ok = nullptr;
    ui::DialogButton* m_cancel = nullptr;
  };

  r->dialog = std::make_unique<ui::DialogWindow>(r->window.get(), "Go to page", 350);
  r->dialog->setContent<JumpView>(r);
  r->dialog->onClosed = [r] { r->dialog.reset(); };
  r->dialog->show();
}

void showNoteDialog(Reader* r, const er::Highlight& hl) {
  class NoteView : public ui::View {
   public:
    NoteView(Reader* reader, er::Highlight h) : m_r(reader), m_hl(std::move(h)) {
      m_quote = addChild<ui::Label>(m_hl.text);
      m_quote->setWrap(true);
      m_quote->setMaximumLineCount(3);
      m_quote->setColor(ui::ColorId::DisabledText);
      m_noteLbl = addChild<ui::Label>("Note");
      m_field = addChild<ui::TextField>(m_hl.note);
      m_field->onAccepted = [this] { save(); };
      m_save = addChild<ui::DialogButton>("Save", true);
      m_save->onClicked = [this] { save(); };
      m_cancel = addChild<ui::DialogButton>("Cancel", false);
      m_cancel->onClicked = [this] { m_r->dialog.reset(); };
    }
    ui::SizeF sizeHint() const override { return {360, 174}; }

   protected:
    void layout() override {
      double w = geometry().width;
      m_quote->setGeometry({0, 0, w, 54});
      m_noteLbl->setGeometry({0, 62, w, 18});
      m_field->setGeometry({0, 84, w, 34});
      m_cancel->setGeometry({w - 178, 132, 84, 34});
      m_save->setGeometry({w - 84, 132, 84, 34});
    }

   private:
    void save() {
      if (m_r->store) {
        m_r->store->setHighlightNote(m_hl.id, m_field->text());
        m_r->highlights = m_r->store->highlights(m_r->path);
        rebuildSidebar(m_r);
      }
      m_r->dialog.reset();
    }
    Reader* m_r;
    er::Highlight m_hl;
    ui::Label* m_quote = nullptr;
    ui::Label* m_noteLbl = nullptr;
    ui::TextField* m_field = nullptr;
    ui::DialogButton* m_save = nullptr;
    ui::DialogButton* m_cancel = nullptr;
  };

  r->dialog = std::make_unique<ui::DialogWindow>(r->window.get(), "Highlight note", 410);
  r->dialog->setContent<NoteView>(r, hl);
  r->dialog->onClosed = [r] { r->dialog.reset(); };
  r->dialog->show();
}

void showDefineDialog(Reader* r, const std::string& word) {
  std::string query = er::dictionaryQuery(word);
  if (query.empty()) query = word;
  auto results = dict().lookup(query);
  std::string body;
  if (results.empty()) {
    body = "No dictionary entry found for \"" + query + "\".";
  } else {
    for (size_t i = 0; i < results.size(); ++i) {
      if (i > 0) body += "\n\n";
      body += results[i].headword + " (" + results[i].dictionary + ")\n" + results[i].text;
    }
  }
  showFootnoteDialog(r, "Define " + query, body);
}

void showFootnoteDialog(Reader* r, const std::string& title, const std::string& text) {
  class TextDialogView : public ui::View {
   public:
    TextDialogView(Reader* reader, const std::string& body) : m_r(reader) {
      m_scroll = addChild<ui::ScrollView>();
      m_lbl = m_scroll->setContent<ui::Label>(body);
      m_lbl->setWrap(true);
      m_ok = addChild<ui::DialogButton>("Close", true);
      m_ok->onClicked = [this] { m_r->dialog.reset(); };
    }
    ui::SizeF sizeHint() const override { return {400, 220}; }

   protected:
    void layout() override {
      double w = geometry().width;
      double h = geometry().height;
      m_scroll->setGeometry({0, 0, w, std::max(0.0, h - 46)});
      m_ok->setGeometry({w - 84, h - 36, 84, 34});
    }

   private:
    Reader* m_r;
    ui::ScrollView* m_scroll = nullptr;
    ui::Label* m_lbl = nullptr;
    ui::DialogButton* m_ok = nullptr;
  };

  r->dialog = std::make_unique<ui::DialogWindow>(r->window.get(), title, 450);
  r->dialog->setContent<TextDialogView>(r, text);
  r->dialog->onClosed = [r] { r->dialog.reset(); };
  r->dialog->show();
}

class ReaderHeaderContent : public ui::View {
 public:
  explicit ReaderHeaderContent(Reader* r) : m_r(r) {
    r->sidebarBtn = addChild<ui::HeaderButton>("", 30);
    r->sidebarBtn->setGlyph("sidebar-show", 15);
    r->sidebarBtn->setToolTip("Sidebar");
    r->sidebarBtn->onClicked = [r] {
      r->sidebarOpen = !r->sidebarOpen;
      if (r->sidebar) r->sidebar->setVisible(r->sidebarOpen);
      if (r->window && r->window->contentView()) r->window->contentView()->requestLayout();
      applySettings(r);
    };

    r->backBtn = addChild<ui::HeaderButton>("", 30);
    r->backBtn->setGlyph("chevron-left", 15);
    r->backBtn->setToolTip("Back");
    r->backBtn->setEnabled(false);
    r->backBtn->onClicked = [r] {
      if (r->history.empty()) return;
      std::string prev = r->history.back();
      r->history.pop_back();
      r->engine.goToPosition(prev);
      renderCurrent(r, 0, false);
      saveState(r);
    };

    r->bmBtn = addChild<ui::HeaderButton>("", 30);
    r->bmBtn->setGlyph("bookmark", 15);
    r->bmBtn->setToolTip("Bookmark");
    r->bmBtn->onClicked = [r] { toggleBookmark(r); };

    r->titleLabel = addChild<ui::Label>(fs::path(r->path).stem().string());
    r->titleLabel->setWeight(600);
    r->titleLabel->setFontSize(13);
    r->titleLabel->setTextAlignment(ui::Label::TextAlignment::Center);
    r->titleLabel->setVerticallyCentered(true);
    r->titleLabel->setElide(ui::Label::Elide::Right);

    r->pageBtn = addChild<ui::Button>("...");
    r->pageBtn->setToolTip("Go to page");
    r->pageBtn->onClicked = [r] { showJumpDialog(r); };

    r->findBtn = addChild<ui::HeaderButton>("", 30);
    r->findBtn->setGlyph("search", 15);
    r->findBtn->setToolTip("Find");
    r->findBtn->onClicked = [r] {
      r->findOpen = !r->findOpen;
      if (r->findBar) r->findBar->setVisible(r->findOpen);
      if (r->window && r->window->contentView()) r->window->contentView()->requestLayout();
      if (r->findOpen && r->findField) r->findField->setFocus(ui::FocusReason::Keyboard);
    };

    r->themeBtn = addChild<ui::HeaderButton>("", 30);
    r->themeBtn->setGlyph("palette", 15);
    r->themeBtn->setToolTip("Theme and text size");
    r->themeBtn->onClicked = [r] {
      r->themeMenu = std::make_unique<ui::Menu>();
      r->themeMenu->addItem("Smaller text", [r] {
        r->fontPx = std::max(12, r->fontPx - 2);
        if (r->store) r->store->setBookIntSetting(r->path, "font_px", r->fontPx);
        applySettings(r);
      });
      r->themeMenu->addItem("Larger text", [r] {
        r->fontPx = std::min(48, r->fontPx + 2);
        if (r->store) r->store->setBookIntSetting(r->path, "font_px", r->fontPx);
        applySettings(r);
      });
      r->themeMenu->addSeparator();
      auto addTheme = [r](const char* name, int val) {
        size_t idx = r->themeMenu->addItem(name, [r, val] {
          r->bookTheme = val;
          if (r->store) {
            if (val < 0) r->store->removeBookIntSetting(r->path, "theme");
            else r->store->setBookIntSetting(r->path, "theme", val);
          }
          applySettings(r);
        });
        r->themeMenu->setItemChecked(idx, r->bookTheme == val);
      };
      addTheme("Follow app theme", -1);
      addTheme("Light", THEME_LIGHT);
      addTheme("Dark", THEME_DARK);
      addTheme("Sepia", THEME_SEPIA);
      r->themeMenu->popupFor(r->themeBtn);
    };

    r->fullBtn = addChild<ui::HeaderButton>("", 30);
    r->fullBtn->setGlyph("view-fullscreen", 15);
    r->fullBtn->setToolTip("Fullscreen");
    r->fullBtn->onClicked = [r] {
      if (!r->window) return;
      r->window->setFullScreen(!r->window->states().fullScreen);
    };

    r->menuBtn = addChild<ui::HeaderButton>("menu", 30);
    r->menuBtn->setToolTip("Menu");
    r->menuBtn->onClicked = [r] {
      r->mainMenu = std::make_unique<ui::Menu>();
      r->mainMenu->addItem("Library", [r] { library_show(r->store); });
      r->mainMenu->addItem("Export highlights", [r] { exportNotes(r); });
      r->mainMenu->addItem("Reading statistics", [r] { statistics_show(r->window.get(), r->store); });
      r->mainMenu->addItem("Preferences", [r] { preferences_show(r->window.get(), r->store); });
      r->mainMenu->popupFor(r->menuBtn);
    };
  }

 protected:
  void layout() override {
    double w = geometry().width;
    double h = geometry().height;
    double lx = 6;
    m_r->sidebarBtn->setGeometry({lx, (h - 30) * 0.5, 30, 30});
    lx += 34;
    m_r->backBtn->setGeometry({lx, (h - 30) * 0.5, 30, 30});
    lx += 34;
    m_r->bmBtn->setGeometry({lx, (h - 30) * 0.5, 30, 30});
    lx += 36;

    double rx = w - 6;
    rx -= 30;
    m_r->menuBtn->setGeometry({rx, (h - 30) * 0.5, 30, 30});
    rx -= 34;
    m_r->fullBtn->setGeometry({rx, (h - 30) * 0.5, 30, 30});
    rx -= 34;
    m_r->themeBtn->setGeometry({rx, (h - 30) * 0.5, 30, 30});
    rx -= 34;
    m_r->findBtn->setGeometry({rx, (h - 30) * 0.5, 30, 30});
    rx -= 96;
    m_r->pageBtn->setGeometry({rx, (h - 28) * 0.5, 88, 28});

    double tw = std::max(0.0, rx - lx - 12);
    m_r->titleLabel->setGeometry({lx, 0, tw, h});
  }

 private:
  Reader* m_r;
};

class ReaderRoot : public ui::View {
 public:
  explicit ReaderRoot(Reader* r) : m_r(r) {
    r->header = addChild<ui::WindowHeader>(44);
    r->header->setContent<ReaderHeaderContent>(r);

    r->findBar = addChild<ui::View>();
    r->findBar->setVisible(false);
    r->findField = r->findBar->addChild<ui::SearchField>("Find in book");
    r->findField->onTextChanged = [r] {
      r->findQuery = r->findField->text();
      r->currentMatch.reset();
    };
    r->findField->onAccepted = [r] { runFind(r, true); };
    r->findPrev = r->findBar->addChild<ui::Button>("Prev");
    r->findPrev->onClicked = [r] { runFind(r, false); };
    r->findNext = r->findBar->addChild<ui::Button>("Next");
    r->findNext->onClicked = [r] { runFind(r, true); };
    r->findClose = r->findBar->addChild<ui::HeaderButton>("close", 26);
    r->findClose->onClicked = [this, r] {
      r->findOpen = false;
      r->findBar->setVisible(false);
      r->currentMatch.reset();
      updateOverlays(r);
      requestLayout();
    };

    r->sidebar = addChild<ui::View>();
    r->sidebar->setVisible(false);
    r->tabs = r->sidebar->addChild<ui::TabBar>(std::vector<std::string>{"Contents", "Bookmarks", "Notes"});
    r->tabs->onCurrentChanged = [r](int idx) {
      r->sidebarTab = idx;
      rebuildSidebar(r);
    };
    r->sideScroll = r->sidebar->addChild<ui::ScrollView>();
    r->sideList = r->sideScroll->setContent<VerticalList>();
    r->exportBtn = r->sidebar->addChild<ui::Button>("Export Markdown");
    r->exportBtn->setVisible(false);
    r->exportBtn->onClicked = [r] { exportNotes(r); };

    r->pageView = addChild<PageView>();
    r->loadingLabel = addChild<ui::Label>("Opening book...");
    r->loadingLabel->setTextAlignment(ui::Label::TextAlignment::Center);
    r->loadingLabel->setVerticallyCentered(true);
    r->loadingLabel->setColor(ui::ColorId::DisabledText);

    r->pageView->onSizeSettled = [r] { applySettings(r); };
    r->pageView->onTurnRequested = [r](int dir) { stepPage(r, dir); };
    r->pageView->onClicked = [r](int px, int py) {
      if (!r->ready) return;
      if (r->selection) {
        r->selection.reset();
        updateOverlays(r);
        return;
      }
      er::LinkTarget link;
      if (r->engine.linkAt(px, py, link)) {
        if (link.external) {
          std::string cmd = "xdg-open '" + link.url + "' >/dev/null 2>&1 &";
          (void)std::system(cmd.c_str());
        } else if (!link.note.empty()) {
          showFootnoteDialog(r, link.text.empty() ? "Footnote" : link.text, link.note);
        } else if (!link.position.empty()) {
          r->history.push_back(r->engine.position());
          r->engine.goToPosition(link.position);
          renderCurrent(r, 0, false);
          saveState(r);
        }
        return;
      }
      double relX = r->pageView->geometry().width > 0
                        ? double(px) / double(std::max(1, int(r->pageView->geometry().width * (r->window ? r->window->scale() : 1.0))))
                        : 0.5;
      if (relX < 0.25) stepPage(r, -1);
      else if (relX > 0.75) stepPage(r, 1);
    };
    r->pageView->onSelectDrag = [r](int x1, int y1, int x2, int y2, bool) {
      if (!r->ready) return;
      er::TextRange tr;
      if (r->engine.selectBetween(x1, y1, x2, y2, tr)) {
        r->selection = tr;
      } else {
        r->selection.reset();
      }
      updateOverlays(r);
    };
    r->pageView->onContextMenu = [r](ui::PointF local, int px, int py) {
      if (!r->ready) return;
      er::TextRange target;
      if (r->selection) target = *r->selection;
      else if (!r->engine.wordAt(px, py, target)) return;

      r->contextMenu = std::make_unique<ui::Menu>();
      r->contextMenu->addItem("Highlight", [r, target] {
        if (r->store) {
          r->store->addHighlight(r->path, target.start, target.end, target.text,
                                 currentChapter(r, r->engine.currentPage()), 0);
          r->highlights = r->store->highlights(r->path);
          r->selection.reset();
          updateOverlays(r);
          rebuildSidebar(r);
        }
      });
      r->contextMenu->addItem("Add note", [r, target] {
        if (r->store) {
          auto id = r->store->addHighlight(r->path, target.start, target.end, target.text,
                                           currentChapter(r, r->engine.currentPage()), 0);
          r->highlights = r->store->highlights(r->path);
          r->selection.reset();
          updateOverlays(r);
          rebuildSidebar(r);
          if (id) {
            for (const auto& h : r->highlights) {
              if (h.id == *id) {
                showNoteDialog(r, h);
                break;
              }
            }
          }
        }
      });
      r->contextMenu->addItem("Define", [r, text = target.text] { showDefineDialog(r, text); });
      r->contextMenu->addItem("Copy", [text = target.text] { ui::Clipboard::setText(text); });
      r->contextMenu->popup(r->window.get(), r->pageView->mapToWindow(local));
    };
  }

 protected:
  void layout() override {
    double w = geometry().width;
    double h = geometry().height;
    double y = 0;
    m_r->header->setGeometry({0, y, w, 44});
    y += 44;

    if (m_r->findOpen) {
      m_r->findBar->setGeometry({0, y, w, 40});
      double fw = std::clamp(w - 220.0, 140.0, 420.0);
      double fx = (w - (fw + 162)) * 0.5;
      m_r->findField->setGeometry({fx, 6, fw, 28});
      m_r->findPrev->setGeometry({fx + fw + 6, 6, 56, 28});
      m_r->findNext->setGeometry({fx + fw + 68, 6, 56, 28});
      m_r->findClose->setGeometry({fx + fw + 130, 7, 26, 26});
      y += 40;
    }

    double sideW = m_r->sidebarOpen ? 290.0 : 0.0;
    double contentH = std::max(0.0, h - y);
    if (m_r->sidebarOpen) {
      m_r->sidebar->setGeometry({0, y, sideW, contentH});
      m_r->tabs->setGeometry({8, 8, sideW - 16, 36});
      double btnH = (m_r->sidebarTab == 2 && !m_r->highlights.empty()) ? 44.0 : 0.0;
      m_r->sideScroll->setGeometry({0, 50, sideW, std::max(0.0, contentH - 50 - btnH)});
      if (btnH > 0) m_r->exportBtn->setGeometry({12, contentH - 38, sideW - 24, 30});
    }
    m_r->pageView->setGeometry({sideW, y, std::max(0.0, w - sideW), contentH});
    m_r->loadingLabel->setGeometry({sideW, y, std::max(0.0, w - sideW), contentH});
  }

  void paint(ui::Painter& p) override {
    p.fillRect(localRect(), ui::Theme::current().background);
    if (m_r->sidebarOpen) {
      double y = 44 + (m_r->findOpen ? 40 : 0);
      p.drawVerticalLine(290, y, std::max(0.0, geometry().height - y), ui::Theme::current().alternateBackground, 1);
    }
  }

 private:
  Reader* m_r;
};

void closeReader(Reader* r) {
  if (!r || r->closed) return;
  r->closed = true;
  r->sessionTimer.stop();
  flushSession(r);
  saveState(r);
  auto loop = cutefish::base::EventLoop::current() ? cutefish::base::EventLoop::current()->handle()
                                                   : cutefish::base::LoopHandle{};
  loop.post([r] {
    auto& list = readers();
    list.erase(std::remove_if(list.begin(), list.end(), [r](const auto& ptr) { return ptr.get() == r; }), list.end());
    library_refresh();
  });
}

}  // namespace

void reader_prefs_changed() {
  for (auto& r : readers()) {
    if (r && r->ready) applySettings(r.get());
  }
}

int reader_open_count() { return int(readers().size()); }

void reader_open(const std::string& path, er::Store* store) {
  for (auto& existing : readers()) {
    if (existing->path == path) {
      if (existing->window) existing->window->activate();
      return;
    }
  }
  if (int(readers().size()) >= kMaxOpenBooks) {
    return;
  }

  auto rPtr = std::make_unique<Reader>();
  Reader* r = rPtr.get();
  r->store = store;
  r->path = path;
  if (store) {
    r->fontPx = store->bookIntSetting(path, "font_px").value_or(22);
    r->bookTheme = store->bookIntSetting(path, "theme").value_or(-1);
    r->bookmarks = store->bookmarks(path);
    r->highlights = store->highlights(path);
  }

  r->window = std::make_unique<ui::Window>();
  r->window->setTitle(fs::path(path).stem().string());
  r->window->setMinimumSize({640, 480});
  r->window->resize({1160, 820});
  r->window->setRestoresSize("reader");
  r->window->setContentView(std::make_unique<ReaderRoot>(r));
  r->toast = std::make_unique<ui::Toast>(r->window.get());

  r->window->addShortcut(0, ui::key::Right, [r] { stepPage(r, 1); });
  r->window->addShortcut(0, ui::key::PageDown, [r] { stepPage(r, 1); });
  r->window->addShortcut(0, ui::key::Space, [r] { stepPage(r, 1); });
  r->window->addShortcut(0, ui::key::Left, [r] { stepPage(r, -1); });
  r->window->addShortcut(0, ui::key::PageUp, [r] { stepPage(r, -1); });
  r->window->addShortcut(0, ui::key::F1 + 10, [r] {
    if (r->window) r->window->setFullScreen(!r->window->states().fullScreen);
  });
  r->window->addShortcut(0, ui::key::Escape, [r] {
    if (r->window && r->window->states().fullScreen) r->window->setFullScreen(false);
    else if (r->findOpen && r->findClose && r->findClose->onClicked) r->findClose->onClicked();
    else if (r->selection) {
      r->selection.reset();
      updateOverlays(r);
    }
  });
  r->window->addShortcut(ui::ControlModifier, ui::key::letter('o'), [r] {
    library_prompt_import(r->window.get(), true);
  });
  r->window->addShortcut(ui::ControlModifier, ui::key::letter('f'), [r] {
    if (r->findBtn && r->findBtn->onClicked) r->findBtn->onClicked();
  });
  r->window->addShortcut(ui::ControlModifier, ui::key::letter('b'), [r] { toggleBookmark(r); });
  r->window->addShortcut(ui::ControlModifier, ui::key::letter('g'), [r] { showJumpDialog(r); });
  r->window->addShortcut(ui::ControlModifier, ui::key::letter('w'), [r] { closeReader(r); });
  r->window->addShortcut(ui::ControlModifier, ui::key::letter(','), [r] {
    preferences_show(r->window.get(), r->store);
  });
  r->window->addShortcut(ui::ControlModifier, ui::key::letter('='), [r] {
    r->fontPx = std::min(48, r->fontPx + 2);
    if (r->store) r->store->setBookIntSetting(r->path, "font_px", r->fontPx);
    applySettings(r);
  });
  r->window->addShortcut(ui::ControlModifier, ui::key::letter('-'), [r] {
    r->fontPx = std::max(12, r->fontPx - 2);
    if (r->store) r->store->setBookIntSetting(r->path, "font_px", r->fontPx);
    applySettings(r);
  });
  r->window->onStatesChanged = [r] { updateHeader(r); };
  r->window->onCloseRequested = [r] { closeReader(r); };

  r->sessionTimer.setInterval(std::chrono::seconds(1));
  r->sessionTimer.setSingleShot(false);
  r->sessionTimer.onTimeout = [r] {
    if (r->window && r->window->isActive() && r->ready) {
      ++r->pendingSeconds;
      if (r->pendingSeconds >= 30) flushSession(r);
    }
  };

  readers().push_back(std::move(rPtr));
  r->window->show();

  auto loop = cutefish::base::EventLoop::current() ? cutefish::base::EventLoop::current()->handle()
                                                   : cutefish::base::LoopHandle{};
  double scale = r->window->scale() > 0 ? r->window->scale() : 1.0;
  int w = int(std::lround(1100 * scale));
  int h = int(std::lround(760 * scale));
  r->spread = wantsSpread(1100.0);
  ThemeColors c = prefs_theme_colors_for(effectiveTheme(r->bookTheme));
  er::EngineSettings es;
  es.fontFamily = prefs_font_family(prefs().fontChoice);
  es.fontSizePx = int(std::lround(r->fontPx * scale));
  es.marginPx = int(std::lround(prefs().margin * scale));
  es.textColor = c.text;
  es.backgroundColor = c.background;
  es.lineSpacingPct = prefs().lineSpacing;
  es.justify = prefs().justify;
  es.spread = r->spread;
  es.hyphenate = prefs().hyphenate;

  std::optional<er::BookState> saved = store ? store->bookState(path) : std::nullopt;
  std::thread([r, path, w, h, es, saved, loop] {
    bool ok = r->engine.open(path, w, h, es);
    if (ok && saved && !saved->position.empty()) r->engine.goToPosition(saved->position);
    loop.post([r, ok] {
      if (r->closed) return;
      if (!ok) {
        if (r->loadingLabel) r->loadingLabel->setText("Could not open this book.");
        return;
      }
      r->ready = true;
      r->bookTitle = r->engine.title();
      r->bookAuthor = r->engine.author();
      r->toc = r->engine.toc();
      if (r->window && !r->bookTitle.empty()) r->window->setTitle(r->bookTitle);
      if (r->loadingLabel) r->loadingLabel->setVisible(false);
      r->sessionTimer.start();
      applySettings(r);
      saveState(r);
      library_refresh();
    });
  }).detach();
}
