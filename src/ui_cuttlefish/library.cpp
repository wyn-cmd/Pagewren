// SPDX-License-Identifier: GPL-3.0-or-later
#include "library.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "base/event_loop.h"
#include "engine.h"
#include "prefs.h"
#include "reader.h"
#include "statistics.h"
#include "store.h"
#include "ui/button.h"
#include "ui/combo_box.h"
#include "ui/dialog_window.h"
#include "ui/file_chooser.h"
#include "ui/file_drop_area.h"
#include "ui/header_button.h"
#include "ui/image.h"
#include "ui/keys.h"
#include "ui/label.h"
#include "ui/menu.h"
#include "ui/painter.h"
#include "ui/progress_bar.h"
#include "ui/scroll_view.h"
#include "ui/search_field.h"
#include "ui/text_field.h"
#include "ui/theme.h"
#include "ui/toast.h"
#include "ui/view.h"
#include "ui/window.h"
#include "ui/window_header.h"
#include "updater.h"

namespace ui = cutefish::ui;
namespace fs = std::filesystem;

namespace {

std::string lowerAscii(std::string s) {
  for (char& c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
  return s;
}

std::string urlToPath(const std::string& url) {
  const std::string prefix = "file://";
  if (url.rfind(prefix, 0) != 0) return url;
  std::string raw = url.substr(prefix.size());
  std::string out;
  out.reserve(raw.size());
  for (size_t i = 0; i < raw.size(); ++i) {
    if (raw[i] == '%' && i + 2 < raw.size()) {
      char hex[3] = {raw[i + 1], raw[i + 2], 0};
      char* end = nullptr;
      long v = std::strtol(hex, &end, 16);
      if (end == hex + 2) {
        out.push_back(char(v));
        i += 2;
        continue;
      }
    }
    out.push_back(raw[i]);
  }
  return out;
}

bool isBookExt(const std::string& path) {
  std::string ext = lowerAscii(fs::path(path).extension().string());
  return ext == ".epub" || ext == ".mobi" || ext == ".azw3" || ext == ".cbz";
}

bool saveCoverPng(const er::PageImage& cover, const std::string& outPath) {
  if (cover.width <= 0 || cover.height <= 0 || cover.pixels.empty()) return false;
  ui::Image img(cover.width, cover.height);
  uint32_t* dst = img.bits();
  const int w = cover.width;
  const int h = cover.height;
  for (int y = 0; y < h; ++y) {
    const uint32_t* srcRow = reinterpret_cast<const uint32_t*>(cover.pixels.data() + size_t(y) * size_t(cover.stride));
    uint32_t* dstRow = dst + size_t(y) * size_t(w);
    for (int x = 0; x < w; ++x) dstRow[x] = srcRow[x] | 0xFF000000u;
  }
  fs::create_directories(fs::path(outPath).parent_path());
  return img.savePng(outPath);
}

enum FilterMode { FILTER_ALL = 0, FILTER_READING = 1, FILTER_UNREAD = 2, FILTER_FINISHED = 3 };
enum SortMode { SORT_RECENT = 0, SORT_TITLE = 1, SORT_AUTHOR = 2, SORT_SERIES = 3 };

struct LibState {
  er::Store* store = nullptr;
  std::unique_ptr<ui::Window> window;
  std::unique_ptr<ui::Toast> toast;
  std::unique_ptr<ui::FileChooser> chooser;
  std::unique_ptr<ui::Menu> menu;
  std::unique_ptr<ui::Menu> cardMenu;
  std::unique_ptr<ui::DialogWindow> editDialog;
  std::unique_ptr<ui::ConfirmDialog> confirmDialog;

  ui::SearchField* searchField = nullptr;
  ui::ComboBox* filterBox = nullptr;
  ui::ComboBox* sortBox = nullptr;
  ui::ScrollView* scroll = nullptr;
  ui::View* gridHost = nullptr;
  ui::Label* statusLabel = nullptr;

  std::string query;
  int filter = FILTER_ALL;
  int sort = SORT_RECENT;
  std::vector<er::LibraryEntry> entries;
  std::unordered_map<std::string, ui::Image> covers;
  std::unordered_map<std::string, bool> coverTried;
  bool importing = false;
};

LibState& lib() {
  static LibState s;
  return s;
}

void showEditDialog(const er::LibraryEntry& entry);
void rebuildGrid();

void importPaths(const std::vector<std::string>& paths, bool openFirst = false) {
  auto& L = lib();
  if (!L.store || paths.empty()) return;
  auto loop = cutefish::base::EventLoop::current() ? cutefish::base::EventLoop::current()->handle()
                                                   : cutefish::base::LoopHandle{};
  std::string booksDir = L.store->booksDir();
  std::string coversDir = L.store->coversDir();
  L.importing = true;
  if (L.statusLabel) L.statusLabel->setText("Importing...");

  std::vector<std::string> copyPaths = paths;
  std::thread([copyPaths, booksDir, coversDir, openFirst, loop] {
    struct Result {
      bool ok = false;
      bool dup = false;
      std::string hash, title, author, series, srcPath, dstPath, coverPath;
      double seriesIndex = 0;
    };
    std::vector<Result> results;
    for (const auto& p : copyPaths) {
      if (!isBookExt(p) && !fs::exists(p)) continue;
      Result res;
      res.srcPath = p;
      res.hash = er::hashFile(p);
      if (res.hash.empty()) {
        results.push_back(std::move(res));
        continue;
      }
      er::BookInfo info;
      if (!er::Engine::readInfo(p, 240, 340, info)) {
        results.push_back(std::move(res));
        continue;
      }
      res.title = info.title.empty() || info.title == res.hash ? fs::path(p).stem().string() : info.title;
      if (res.title.empty()) res.title = fs::path(p).stem().string();
      res.author = info.author;
      res.series = info.series;
      res.seriesIndex = info.seriesIndex;
      res.dstPath = (fs::path(booksDir) / (res.hash + ".epub")).string();
      res.coverPath = (fs::path(coversDir) / (res.hash + ".png")).string();
      std::error_code ec;
      fs::create_directories(booksDir, ec);
      if (!fs::exists(res.dstPath, ec)) {
        fs::copy_file(p, res.dstPath, fs::copy_options::overwrite_existing, ec);
        if (ec) {
          results.push_back(std::move(res));
          continue;
        }
      }
      if (info.hasCover) saveCoverPng(info.cover, res.coverPath);
      res.ok = true;
      results.push_back(std::move(res));
    }

    loop.post([results = std::move(results), openFirst] {
      auto& L = lib();
      L.importing = false;
      if (!L.store) return;
      int added = 0, failed = 0, dup = 0;
      std::string firstPath;
      for (const auto& r : results) {
        if (!r.ok) {
          ++failed;
          continue;
        }
        if (firstPath.empty()) firstPath = r.dstPath;
        if (L.store->libraryEntryByHash(r.hash)) {
          ++dup;
          continue;
        }
        if (L.store->addLibraryEntry(r.hash, r.title, r.author, r.series, r.seriesIndex)) ++added;
        else ++failed;
      }
      if (L.statusLabel) L.statusLabel->setText("");
      if (L.toast) {
        if (added > 0) L.toast->show("Added " + std::to_string(added) + (added == 1 ? " book" : " books"), ui::Toast::Short);
        else if (dup > 0) L.toast->show("Already in library", ui::Toast::Short);
        else if (failed > 0) L.toast->show("Could not import selected file", ui::Toast::Short);
      }
      library_refresh();
      if (openFirst && !firstPath.empty()) reader_open(firstPath, L.store);
    });
  }).detach();
}

const ui::Image* coverFor(const er::LibraryEntry& e) {
  auto& cache = lib().covers;
  auto it = cache.find(e.hash);
  if (it != cache.end()) return it->second.isNull() ? nullptr : &it->second;
  ui::Image img;
  if (!e.coverPath.empty() && fs::exists(e.coverPath)) img = ui::Image::fromFile(e.coverPath);
  auto [ins, _] = cache.emplace(e.hash, std::move(img));
  return ins->second.isNull() ? nullptr : &ins->second;
}

class BookCard : public ui::View {
 public:
  explicit BookCard(er::LibraryEntry entry) : m_entry(std::move(entry)) {
    m_title = addChild<ui::Label>(m_entry.title.empty() ? "Untitled" : m_entry.title);
    m_title->setFontSize(13);
    m_title->setWeight(600);
    m_title->setMaximumLineCount(2);
    m_title->setWrap(true);

    std::string sub = m_entry.author;
    if (!m_entry.series.empty()) {
      char sbuf[64];
      if (m_entry.seriesIndex > 0) std::snprintf(sbuf, sizeof sbuf, "%s #%.4g", m_entry.series.c_str(), m_entry.seriesIndex);
      else std::snprintf(sbuf, sizeof sbuf, "%s", m_entry.series.c_str());
      sub = sub.empty() ? sbuf : sub + " - " + sbuf;
    }
    m_author = addChild<ui::Label>(sub);
    m_author->setFontSize(11);
    m_author->setColor(ui::ColorId::DisabledText);
    m_author->setElide(ui::Label::Elide::Right);
  }

  ui::SizeF sizeHint() const override { return {164, 286}; }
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
  void pointerPress(const ui::PointerEvent& ev) override {
    if (ev.button == ui::MouseButton::Right) {
      auto& L = lib();
      L.cardMenu = std::make_unique<ui::Menu>();
      er::LibraryEntry copy = m_entry;
      L.cardMenu->addItem("Open", [copy] { reader_open(copy.path, lib().store); });
      L.cardMenu->addItem("Edit details", [copy] { showEditDialog(copy); });
      L.cardMenu->addSeparator();
      L.cardMenu->addItem("Remove from library", [copy] {
        auto& L2 = lib();
        L2.confirmDialog = std::make_unique<ui::ConfirmDialog>(
            L2.window.get(), "Remove book",
            "Remove \"" + copy.title + "\" from the library? Its reading progress and notes will also be removed.");
        L2.confirmDialog->setConfirmText("Remove");
        L2.confirmDialog->setDestructive(true);
        L2.confirmDialog->onAccepted = [id = copy.id, hash = copy.hash] {
          auto& L3 = lib();
          if (L3.store) L3.store->removeLibraryEntry(id);
          L3.covers.erase(hash);
          L3.confirmDialog.reset();
          library_refresh();
        };
        L2.confirmDialog->onRejected = [] { lib().confirmDialog.reset(); };
        L2.confirmDialog->show();
      });
      L.cardMenu->popup(L.window.get(), mapToWindow(ev.position));
      return;
    }
    if (ev.button == ui::MouseButton::Left) {
      reader_open(m_entry.path, lib().store);
    }
  }

  void layout() override {
    double w = geometry().width;
    m_title->setGeometry({8, 224, std::max(0.0, w - 16), 34});
    m_author->setGeometry({8, 258, std::max(0.0, w - 16), 18});
  }

  void paint(ui::Painter& p) override {
    const auto& th = ui::Theme::current();
    ui::RectF r = localRect();
    if (m_hovered) {
      p.fillRoundedRect(r, 12, th.alternateBackground);
    }

    ui::RectF coverRect{12, 10, std::max(0.0, r.width - 24), 204};
    if (const ui::Image* img = coverFor(m_entry)) {
      p.save();
      p.clipRoundedRect(coverRect, 8);
      double scale = std::max(coverRect.width / double(img->width()), coverRect.height / double(img->height()));
      double dw = double(img->width()) * scale;
      double dh = double(img->height()) * scale;
      p.drawImage(*img, {coverRect.x + (coverRect.width - dw) * 0.5, coverRect.y + (coverRect.height - dh) * 0.5, dw, dh});
      p.restore();
    } else {
      p.fillRoundedRect(coverRect, 8, th.secondBackground);
    }
    p.strokeRoundedRect(coverRect, 8, ui::Color::fromArgb(0x22000000), 1);

    if (m_entry.started && m_entry.progress > 0.0) {
      ui::RectF barBg{12, 217, std::max(0.0, r.width - 24), 3};
      p.fillRoundedRect(barBg, 1.5, th.alternateBackground);
      double fw = barBg.width * std::clamp(m_entry.progress, 0.0, 1.0);
      if (fw > 1.0) p.fillRoundedRect({barBg.x, barBg.y, fw, 3}, 1.5, ui::Color::rgb(prefs_accent_color()));
    }
  }

 private:
  er::LibraryEntry m_entry;
  ui::Label* m_title = nullptr;
  ui::Label* m_author = nullptr;
  bool m_hovered = false;
};

class GridContainer : public ui::View {
 public:
  void setCards(std::vector<er::LibraryEntry> items, bool showContinue) {
    while (!children().empty()) takeChild(children().back().get());
    m_cards.clear();
    m_continueLabel = nullptr;
    m_continueCard = nullptr;
    m_allLabel = nullptr;
    m_emptyLabel = nullptr;

    if (items.empty()) {
      m_emptyLabel = addChild<ui::Label>(
          "No books yet. Click + or drop EPUB, MOBI, AZW3, or CBZ files here.");
      m_emptyLabel->setTextAlignment(ui::Label::TextAlignment::Center);
      m_emptyLabel->setColor(ui::ColorId::DisabledText);
      m_emptyLabel->setWrap(true);
      requestLayout();
      return;
    }

    if (showContinue) {
      for (const auto& e : items) {
        if (e.started && e.progress < 0.99) {
          m_continueLabel = addChild<ui::Label>("Continue reading");
          m_continueLabel->setFontSize(14);
          m_continueLabel->setWeight(600);
          m_continueCard = addChild<BookCard>(e);
          break;
        }
      }
      m_allLabel = addChild<ui::Label>("Library");
      m_allLabel->setFontSize(14);
      m_allLabel->setWeight(600);
    }

    for (auto& e : items) m_cards.push_back(addChild<BookCard>(e));
    requestLayout();
  }

  double heightForWidth(double width) const override {
    if (m_emptyLabel) return 260;
    double pad = 24;
    double cardW = 164;
    double cardH = 286;
    double gap = 14;
    int cols = std::max(1, int((std::max(cardW, width - 2 * pad) + gap) / (cardW + gap)));
    int rows = (int(m_cards.size()) + cols - 1) / cols;
    double y = pad;
    if (m_continueLabel && m_continueCard) y += 26 + cardH + 20;
    if (m_allLabel) y += 26;
    return y + rows * (cardH + gap) + pad;
  }

  ui::SizeF sizeHint() const override { return {800, heightForWidth(800)}; }

 protected:
  void layout() override {
    double w = geometry().width;
    if (m_emptyLabel) {
      m_emptyLabel->setGeometry({40, 100, std::max(0.0, w - 80), 60});
      return;
    }
    double pad = 24;
    double cardW = 164;
    double cardH = 286;
    double gap = 14;
    int cols = std::max(1, int((std::max(cardW, w - 2 * pad) + gap) / (cardW + gap)));
    double y = pad;
    if (m_continueLabel && m_continueCard) {
      m_continueLabel->setGeometry({pad, y, w - 2 * pad, 20});
      y += 26;
      m_continueCard->setGeometry({pad, y, cardW, cardH});
      y += cardH + 20;
    }
    if (m_allLabel) {
      m_allLabel->setGeometry({pad, y, w - 2 * pad, 20});
      y += 26;
    }
    for (size_t i = 0; i < m_cards.size(); ++i) {
      int col = int(i) % cols;
      int row = int(i) / cols;
      m_cards[i]->setGeometry({pad + col * (cardW + gap), y + row * (cardH + gap), cardW, cardH});
    }
  }

 private:
  ui::Label* m_continueLabel = nullptr;
  BookCard* m_continueCard = nullptr;
  ui::Label* m_allLabel = nullptr;
  ui::Label* m_emptyLabel = nullptr;
  std::vector<BookCard*> m_cards;
};

class EditDetailsView : public ui::View {
 public:
  explicit EditDetailsView(const er::LibraryEntry& e, std::function<void()> onDone)
      : m_entry(e), m_onDone(std::move(onDone)) {
    m_titleLbl = addChild<ui::Label>("Title");
    m_titleField = addChild<ui::TextField>(e.title);
    m_authorLbl = addChild<ui::Label>("Author");
    m_authorField = addChild<ui::TextField>(e.author);
    m_seriesLbl = addChild<ui::Label>("Series");
    m_seriesField = addChild<ui::TextField>(e.series);
    m_indexLbl = addChild<ui::Label>("Series number");
    char idxBuf[32] = "";
    if (e.seriesIndex > 0) std::snprintf(idxBuf, sizeof idxBuf, "%.4g", e.seriesIndex);
    m_indexField = addChild<ui::TextField>(idxBuf);

    m_saveBtn = addChild<ui::DialogButton>("Save", true);
    m_saveBtn->onClicked = [this] {
      double idx = 0;
      if (!m_indexField->text().empty()) idx = std::strtod(m_indexField->text().c_str(), nullptr);
      if (lib().store) {
        lib().store->setLibraryDetails(m_entry.id, m_titleField->text(), m_authorField->text(),
                                       m_seriesField->text(), idx > 0 ? idx : 0.0);
      }
      library_refresh();
      if (m_onDone) m_onDone();
    };
    m_cancelBtn = addChild<ui::DialogButton>("Cancel", false);
    m_cancelBtn->onClicked = [this] {
      if (m_onDone) m_onDone();
    };
  }

  ui::SizeF sizeHint() const override { return {340, 290}; }

 protected:
  void layout() override {
    double w = geometry().width;
    double y = 0;
    auto place = [&](ui::Label* l, ui::TextField* f) {
      l->setGeometry({0, y, w, 18});
      y += 20;
      f->setGeometry({0, y, w, 34});
      y += 42;
    };
    place(m_titleLbl, m_titleField);
    place(m_authorLbl, m_authorField);
    place(m_seriesLbl, m_seriesField);
    place(m_indexLbl, m_indexField);
    y += 4;
    m_cancelBtn->setGeometry({w - 190, y, 90, 34});
    m_saveBtn->setGeometry({w - 92, y, 92, 34});
  }

 private:
  er::LibraryEntry m_entry;
  std::function<void()> m_onDone;
  ui::Label* m_titleLbl = nullptr;
  ui::TextField* m_titleField = nullptr;
  ui::Label* m_authorLbl = nullptr;
  ui::TextField* m_authorField = nullptr;
  ui::Label* m_seriesLbl = nullptr;
  ui::TextField* m_seriesField = nullptr;
  ui::Label* m_indexLbl = nullptr;
  ui::TextField* m_indexField = nullptr;
  ui::DialogButton* m_saveBtn = nullptr;
  ui::DialogButton* m_cancelBtn = nullptr;
};

void showEditDialog(const er::LibraryEntry& entry) {
  auto& L = lib();
  L.editDialog = std::make_unique<ui::DialogWindow>(L.window.get(), "Edit book details", 400);
  L.editDialog->setContent<EditDetailsView>(entry, [] { lib().editDialog.reset(); });
  L.editDialog->onClosed = [] { lib().editDialog.reset(); };
  L.editDialog->show();
}

void rebuildGrid() {
  auto& L = lib();
  if (!L.gridHost) return;
  std::vector<er::LibraryEntry> filtered;
  std::string q = lowerAscii(L.query);

  for (const auto& e : L.entries) {
    if (L.filter == FILTER_READING && (!e.started || e.progress >= 0.99)) continue;
    if (L.filter == FILTER_UNREAD && e.started) continue;
    if (L.filter == FILTER_FINISHED && (!e.started || e.progress < 0.99)) continue;
    if (!q.empty()) {
      std::string hay = lowerAscii(e.title + " " + e.author + " " + e.series);
      if (hay.find(q) == std::string::npos) continue;
    }
    filtered.push_back(e);
  }

  switch (L.sort) {
    case SORT_TITLE:
      std::sort(filtered.begin(), filtered.end(), [](const auto& a, const auto& b) {
        return lowerAscii(a.title) < lowerAscii(b.title);
      });
      break;
    case SORT_AUTHOR:
      std::sort(filtered.begin(), filtered.end(), [](const auto& a, const auto& b) {
        std::string aa = lowerAscii(a.author), bb = lowerAscii(b.author);
        return aa != bb ? aa < bb : lowerAscii(a.title) < lowerAscii(b.title);
      });
      break;
    case SORT_SERIES:
      std::sort(filtered.begin(), filtered.end(), [](const auto& a, const auto& b) {
        std::string sa = lowerAscii(a.series), sb = lowerAscii(b.series);
        if (sa.empty() != sb.empty()) return !sa.empty();
        if (sa != sb) return sa < sb;
        return a.seriesIndex < b.seriesIndex;
      });
      break;
    default: break;  // recent is store default
  }

  bool showContinue = q.empty() && L.filter == FILTER_ALL && L.sort == SORT_RECENT;
  static_cast<GridContainer*>(L.gridHost)->setCards(std::move(filtered), showContinue);
}

class HeaderContent : public ui::View {
 public:
  HeaderContent() {
    auto& L = lib();
    m_title = addChild<ui::Label>("Pagewren");
    m_title->setWeight(600);
    m_title->setFontSize(14);
    m_title->setVerticallyCentered(true);

    L.searchField = addChild<ui::SearchField>("Search library");
    L.searchField->onTextChanged = [] {
      lib().query = lib().searchField->text();
      rebuildGrid();
    };

    L.filterBox = addChild<ui::ComboBox>(std::vector<std::string>{"All", "Reading", "Unread", "Finished"});
    L.filterBox->setCurrentIndex(0);
    L.filterBox->onActivated = [](int idx) {
      lib().filter = idx;
      rebuildGrid();
    };

    L.sortBox = addChild<ui::ComboBox>(std::vector<std::string>{"Recent", "Title", "Author", "Series"});
    L.sortBox->setCurrentIndex(0);
    L.sortBox->onActivated = [](int idx) {
      lib().sort = idx;
      rebuildGrid();
    };

    m_add = addChild<ui::HeaderButton>("add", 30);
    m_add->setToolTip("Add books");
    m_add->onClicked = [] { library_prompt_import(lib().window.get(), false); };

    m_menu = addChild<ui::HeaderButton>("menu", 30);
    m_menu->setToolTip("Menu");
    m_menu->onClicked = [this] {
      auto& L2 = lib();
      L2.menu = std::make_unique<ui::Menu>();
      L2.menu->addItem("Reading statistics", [] { statistics_show(lib().window.get(), lib().store); });
      L2.menu->addItem("Preferences", [] { preferences_show(lib().window.get(), lib().store); });
      L2.menu->addSeparator();
      L2.menu->addItem("Check for updates", [] { updater_check_now(lib().window.get(), lib().store); });
      L2.menu->popupFor(m_menu);
    };
  }

 protected:
  void layout() override {
    double w = geometry().width;
    double h = geometry().height;
    m_title->setGeometry({8, 0, 100, h});
    double x = w - 8;
    x -= 30;
    m_menu->setGeometry({x, (h - 30) * 0.5, 30, 30});
    x -= 34;
    m_add->setGeometry({x, (h - 30) * 0.5, 30, 30});
    x -= 106;
    lib().sortBox->setGeometry({x, (h - 28) * 0.5, 98, 28});
    x -= 106;
    lib().filterBox->setGeometry({x, (h - 28) * 0.5, 98, 28});
    double sx = 114;
    double sw = std::clamp(x - sx - 12, 120.0, 260.0);
    lib().searchField->setGeometry({sx, (h - 28) * 0.5, sw, 28});
  }

 private:
  ui::Label* m_title = nullptr;
  ui::HeaderButton* m_add = nullptr;
  ui::HeaderButton* m_menu = nullptr;
};

class LibraryRoot : public ui::View {
 public:
  LibraryRoot() {
    auto& L = lib();
    m_header = addChild<ui::WindowHeader>(44);
    m_header->setContent<HeaderContent>();

    m_drop = addChild<ui::FileDropArea>();
    m_drop->filter = [](const std::string& url) { return isBookExt(urlToPath(url)); };
    m_drop->onDropped = [](const std::vector<std::string>& urls) {
      std::vector<std::string> paths;
      for (const auto& u : urls) paths.push_back(urlToPath(u));
      importPaths(paths);
    };

    L.scroll = m_drop->addChild<ui::ScrollView>();
    L.gridHost = L.scroll->setContent<GridContainer>();
  }

 protected:
  void layout() override {
    double w = geometry().width;
    double h = geometry().height;
    m_header->setGeometry({0, 0, w, 44});
    m_drop->setGeometry({0, 44, w, std::max(0.0, h - 44)});
  }

  void paint(ui::Painter& p) override {
    p.fillRect(localRect(), ui::Theme::current().background);
  }

 private:
  ui::WindowHeader* m_header = nullptr;
  ui::FileDropArea* m_drop = nullptr;
};

}  // namespace

void backfillMissingCovers() {
  auto& L = lib();
  if (!L.store) return;
  struct Job { std::string hash, bookPath, coverPath; };
  std::vector<Job> jobs;
  for (const auto& e : L.entries) {
    if (L.coverTried.count(e.hash)) continue;
    if (!e.coverPath.empty() && fs::exists(e.coverPath)) continue;
    L.coverTried[e.hash] = true;
    jobs.push_back({e.hash, e.path, e.coverPath});
  }
  if (jobs.empty()) return;
  auto loop = cutefish::base::EventLoop::current() ? cutefish::base::EventLoop::current()->handle()
                                                   : cutefish::base::LoopHandle{};
  std::thread([jobs = std::move(jobs), loop] {
    std::vector<std::string> updated;
    for (const auto& j : jobs) {
      er::BookInfo info;
      if (er::Engine::readInfo(j.bookPath, 240, 340, info) && info.hasCover) {
        if (saveCoverPng(info.cover, j.coverPath)) updated.push_back(j.hash);
      }
    }
    if (updated.empty()) return;
    loop.post([updated = std::move(updated)] {
      auto& L2 = lib();
      for (const auto& h : updated) L2.covers.erase(h);
      rebuildGrid();
    });
  }).detach();
}

void library_refresh() {
  auto& L = lib();
  if (!L.store || !L.window) return;
  L.entries = L.store->libraryEntries();
  rebuildGrid();
  backfillMissingCovers();
}

void library_prompt_import(ui::Window* parent, bool openImported) {
  auto& L = lib();
  if (!L.store) return;
  L.chooser = std::make_unique<ui::FileChooser>(parent ? parent : L.window.get());
  L.chooser->setMode(ui::FileChooser::Mode::OpenFiles);
  L.chooser->setTitle("Open or import books");
  L.chooser->setFilters({
      ui::FileChooser::Filter::fromNameFilter("E-books (*.epub *.mobi *.azw3 *.cbz)"),
  });
  L.chooser->onAccepted = [openImported](const std::vector<std::string>& paths, const std::string&) {
    importPaths(paths, openImported);
    lib().chooser.reset();
  };
  L.chooser->onRejected = [] { lib().chooser.reset(); };
  L.chooser->open();
}

void library_show(er::Store* store) {
  auto& L = lib();
  L.store = store;
  if (L.window) {
    L.window->activate();
    library_refresh();
    return;
  }

  L.window = std::make_unique<ui::Window>();
  L.window->setTitle("Pagewren");
  L.window->setMinimumSize({640, 480});
  L.window->resize({1020, 720});
  L.window->setRestoresSize("library");
  L.window->setContentView(std::make_unique<LibraryRoot>());
  L.toast = std::make_unique<ui::Toast>(L.window.get());

  L.window->addShortcut(ui::ControlModifier, ui::key::letter('o'), [] {
    library_prompt_import(lib().window.get(), true);
  });
  L.window->addShortcut(ui::ControlModifier, ui::key::letter('f'), [] {
    if (lib().searchField) lib().searchField->setFocus(ui::FocusReason::Keyboard);
  });
  L.window->addShortcut(ui::ControlModifier, ui::key::letter(','), [] {
    preferences_show(lib().window.get(), lib().store);
  });
  L.window->onCloseRequested = [] {
    lib().toast.reset();
    lib().window.reset();
  };

  L.window->show();
  library_refresh();
  updater_start(L.window.get(), L.store);
}
