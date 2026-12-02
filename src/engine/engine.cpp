// SPDX-License-Identifier: GPL-3.0-or-later
#include "engine.h"

#include <fontconfig/fontconfig.h>

#include <algorithm>
#include <cstdio>
#include <fstream>
#include <mutex>
#include <set>
#include <sstream>

#include "lvdocview.h"  // crengine: private to this layer
#include "lvfntman.h"

namespace er {
namespace {

// Process-wide crengine setup. crengine needs its font manager before any LVDocView exists.
struct Globals {
  Globals() { ok = InitFontManager(lString8::empty_str); }
  ~Globals() { ShutdownFontManager(); }
  bool ok = false;
  std::set<std::string> registered;  // font files already given to crengine
};
Globals& globals() {
  static Globals g;
  return g;
}

// Register one family's regular/bold, roman/italic files with crengine; return how many are usable.
int registerFamily(const std::string& family) {
  Globals& g = globals();
  if (!FcInit()) return 0;
  int added = 0;
  const int weights[] = {FC_WEIGHT_REGULAR, FC_WEIGHT_BOLD};
  const int slants[] = {FC_SLANT_ROMAN, FC_SLANT_ITALIC};
  for (int w : weights) {
    for (int sl : slants) {
      FcPattern* pat = FcPatternCreate();
      FcPatternAddString(pat, FC_FAMILY, reinterpret_cast<const FcChar8*>(family.c_str()));
      FcPatternAddInteger(pat, FC_WEIGHT, w);
      FcPatternAddInteger(pat, FC_SLANT, sl);
      FcConfigSubstitute(nullptr, pat, FcMatchPattern);
      FcDefaultSubstitute(pat);
      FcResult res;
      FcPattern* match = FcFontMatch(nullptr, pat, &res);
      FcChar8* file = nullptr;
      if (match && FcPatternGetString(match, FC_FILE, 0, &file) == FcResultMatch) {
        std::string path(reinterpret_cast<const char*>(file));
        // Count fonts already registered by an earlier open too, or a second book would report "no font".
        if (!g.registered.insert(path).second) ++added;
        else if (fontMan->RegisterFont(lString8(path.c_str()))) ++added;
      }
      if (match) FcPatternDestroy(match);
      FcPatternDestroy(pat);
    }
  }
  return added;
}

// crengine's font manager and caches are process-global and not thread-safe.
std::recursive_mutex& crMutex() {
  static std::recursive_mutex m;
  return m;
}
#define ER_LOCK std::lock_guard<std::recursive_mutex> er_lock(crMutex())

std::string readFile(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  std::ostringstream ss;
  ss << in.rdbuf();
  return ss.str();
}

std::string toUtf8(const lString32& s) { return UnicodeToUtf8(s).c_str(); }

}  // namespace

struct Engine::Impl {
  std::unique_ptr<LVDocView> view;
  int w = 0, h = 0, fontPx = 0, marginPx = 0;
  bool stale = true;  // layout out of date (new document or new viewport)
  void ensureLayout() {
    if (view && stale) { view->Render(); stale = false; }
  }
};

Engine::Engine() : impl_(new Impl) {}
Engine::~Engine() = default;

bool Engine::open(const std::string& path, int w, int h, const EngineSettings& s) {
  ER_LOCK;
  if (!globals().ok) return false;
  if (registerFamily(s.fontFamily) == 0 && registerFamily("serif") == 0) {
    std::fprintf(stderr, "engine: no usable font found\n");
    return false;
  }
  auto view = std::make_unique<LVDocView>(32, true);
  view->setViewMode(DVM_PAGES, 1);
  view->setPageHeaderInfo(0);  // no header/status line: the UI owns all chrome
  view->setPageMargins(lvRect(s.marginPx, s.marginPx, s.marginPx, s.marginPx));
  view->setDefaultFontFace(lString8(s.fontFamily.c_str()));
  view->setFontSize(s.fontSizePx);
  view->setTextColor(s.textColor);
  view->setBackgroundColor(s.backgroundColor);
  std::string css = readFile(std::string(ER_CSS_DIR) + "/epub.css");
  if (css.empty()) std::fprintf(stderr, "engine: warning: epub.css not found in %s\n", ER_CSS_DIR);
  view->setStyleSheet(lString8(css.c_str()));
  view->Resize(w, h);
  if (!view->LoadDocument(path.c_str())) return false;
  impl_->view = std::move(view);
  impl_->w = w;
  impl_->h = h;
  impl_->fontPx = s.fontSizePx;
  impl_->marginPx = s.marginPx;
  impl_->stale = true;
  return true;
}

bool Engine::isOpen() const { return impl_->view != nullptr; }

void Engine::resize(int w, int h) {
  ER_LOCK;
  if (!impl_->view || (w == impl_->w && h == impl_->h)) return;
  impl_->w = w;
  impl_->h = h;
  impl_->stale = true;
  impl_->view->Resize(w, h);
}

void Engine::apply(int w, int h, int fontSizePx, int marginPx) {
  ER_LOCK;
  Impl& I = *impl_;
  if (!I.view) return;
  if (w == I.w && h == I.h && fontSizePx == I.fontPx && marginPx == I.marginPx) return;
  ldomXPointer here;
  if (!I.stale) here = I.view->getBookmark();  // a stale layout has no meaningful position yet
  if (fontSizePx != I.fontPx) I.view->setFontSize(fontSizePx);
  if (marginPx != I.marginPx) I.view->setPageMargins(lvRect(marginPx, marginPx, marginPx, marginPx));
  if (w != I.w || h != I.h) I.view->Resize(w, h);
  I.w = w;
  I.h = h;
  I.fontPx = fontSizePx;
  I.marginPx = marginPx;
  I.stale = true;
  I.ensureLayout();
  if (!here.isNull()) I.view->goToBookmark(here);
}

int Engine::pageCount() {
  ER_LOCK;
  impl_->ensureLayout();
  return impl_->view ? impl_->view->getPageCount() : 0;
}
int Engine::currentPage() {
  ER_LOCK;
  impl_->ensureLayout();
  return impl_->view ? impl_->view->getCurPage() : 0;
}

bool Engine::nextPage() {
  ER_LOCK;
  if (!impl_->view) return false;
  impl_->ensureLayout();
  int before = impl_->view->getCurPage();
  impl_->view->doCommand(DCMD_PAGEDOWN, 1);
  return impl_->view->getCurPage() != before;
}

bool Engine::prevPage() {
  ER_LOCK;
  if (!impl_->view) return false;
  impl_->ensureLayout();
  int before = impl_->view->getCurPage();
  impl_->view->doCommand(DCMD_PAGEUP, 1);
  return impl_->view->getCurPage() != before;
}

void Engine::render(PageImage& out) {
  ER_LOCK;
  if (!impl_->view) return;
  impl_->ensureLayout();
  LVColorDrawBuf buf(impl_->w, impl_->h, 32);
  impl_->view->Draw(buf, false);
  out.width = impl_->w;
  out.height = impl_->h;
  out.stride = impl_->w * 4;
  out.pixels.resize(static_cast<size_t>(out.stride) * out.height);
  for (int y = 0; y < out.height; ++y)
    std::copy_n(buf.GetScanLine(y), out.stride, out.pixels.data() + static_cast<size_t>(y) * out.stride);
}

std::string Engine::position() {
  ER_LOCK;
  if (!impl_->view) return "";
  impl_->ensureLayout();
  ldomXPointer p = impl_->view->getBookmark();
  return p.isNull() ? "" : toUtf8(p.toString());
}

bool Engine::goToPosition(const std::string& position) {
  ER_LOCK;
  if (!impl_->view || position.empty()) return false;
  impl_->ensureLayout();
  ldomXPointer p = impl_->view->getDocument()->createXPointer(Utf8ToUnicode(lString8(position.c_str())));
  if (p.isNull()) return false;
  impl_->view->goToBookmark(p);
  return true;
}

void Engine::goToPage(int page) {
  ER_LOCK;
  if (!impl_->view) return;
  impl_->ensureLayout();
  int last = impl_->view->getPageCount() - 1;
  impl_->view->goToPage(std::max(0, std::min(page, last)));
}

std::vector<TocEntry> Engine::toc() {
  ER_LOCK;
  std::vector<TocEntry> out;
  if (!impl_->view) return out;
  impl_->ensureLayout();
  LVPtrVector<LVTocItem, false> items;
  impl_->view->getFlatToc(items);
  for (int i = 0; i < items.length(); ++i) {
    LVTocItem* it = items[i];
    TocEntry e;
    e.title = toUtf8(it->getName());
    e.level = std::max(0, it->getLevel() - 1);  // crengine: 0 is the root, 1 is top level
    e.page = it->getPage();
    e.position = toUtf8(it->getPath());
    out.push_back(std::move(e));
  }
  return out;
}

bool Engine::readInfo(const std::string& path, int thumbW, int thumbH, BookInfo& out) {
  out = BookInfo();
  Engine e;
  if (!e.open(path, 600, 800)) return false;
  ER_LOCK;
  out.title = e.title();
  out.author = e.author();
  LVStreamRef stream = e.impl_->view->getCoverPageImageStream();
  if (stream.isNull() || thumbW <= 0 || thumbH <= 0) return true;
  LVImageSourceRef img = LVCreateStreamCopyImageSource(stream);
  if (img.isNull()) return true;
  int iw = img->GetWidth(), ih = img->GetHeight();
  if (iw <= 0 || ih <= 0) return true;  // undecodable cover: the book is still fine
  double k = std::min(double(thumbW) / iw, double(thumbH) / ih);
  if (k > 1) k = 1;  // never upscale
  int w = std::max(1, int(iw * k)), h = std::max(1, int(ih * k));
  LVColorDrawBuf buf(w, h, 32);
  buf.Clear(0xFFFFFF);
  buf.Draw(img, 0, 0, w, h, true);
  out.cover.width = w;
  out.cover.height = h;
  out.cover.stride = w * 4;
  out.cover.pixels.resize(static_cast<size_t>(out.cover.stride) * h);
  for (int y = 0; y < h; ++y)
    std::copy_n(buf.GetScanLine(y), out.cover.stride, out.cover.pixels.data() + static_cast<size_t>(y) * out.cover.stride);
  out.hasCover = true;
  return true;
}

std::string Engine::title() const {
  ER_LOCK;
  return impl_->view ? toUtf8(impl_->view->getTitle()) : "";
}
std::string Engine::author() const {
  ER_LOCK;
  return impl_->view ? toUtf8(impl_->view->getAuthors()) : "";
}

}  // namespace er
