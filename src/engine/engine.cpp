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
// `face` (optional) receives the real family name fontconfig matched, which is the name crengine knows.
int registerFamily(const std::string& family, std::string* face = nullptr) {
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
        FcChar8* fam = nullptr;
        if (face && face->empty() && FcPatternGetString(match, FC_FAMILY, 0, &fam) == FcResultMatch)
          *face = reinterpret_cast<const char*>(fam);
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

// Installed builds have the stylesheet in <datadir>/pagewren; a build tree does
// not, so fall back to the crengine checkout. First directory that has it wins.
std::string stylesheetDirectory() {
  for (const char* dir : {ER_CSS_DIR, ER_CSS_DIR_SOURCE}) {
    std::ifstream in(std::string(dir) + "/epub.css");
    if (in.good()) return dir;
  }
  return ER_CSS_DIR;
}

std::string toUtf8(const lString32& s) { return UnicodeToUtf8(s).c_str(); }

// The stylesheet crengine applies under the book's own CSS.
std::string styleSheetFor(const std::string& base, const EngineSettings& s, const std::string& face) {
  std::string css = base;
  if (s.justify) css += "\nbody, p, div { text-align: justify; }\n";
  if (s.forceFont && !face.empty()) css += "\nbody, body * { font-family: \"" + face + "\" !important; }\n";
  return css;
}

}  // namespace

struct Engine::Impl {
  std::unique_ptr<LVDocView> view;
  int w = 0, h = 0;
  EngineSettings cur;
  std::string baseCss, face;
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
  std::string face;
  if (registerFamily(s.fontFamily, &face) == 0) {
    face.clear();
    if (registerFamily("serif", &face) == 0) {
      std::fprintf(stderr, "engine: no usable font found\n");
      return false;
    }
  }
  auto view = std::make_unique<LVDocView>(32, true);
  view->setViewMode(DVM_PAGES, 1);
  view->setPageHeaderInfo(0);  // no header/status line: the UI owns all chrome
  view->setPageMargins(lvRect(s.marginPx, s.marginPx, s.marginPx, s.marginPx));
  view->setDefaultFontFace(lString8(face.c_str()));
  view->setFontSize(s.fontSizePx);
  view->setTextColor(s.textColor);
  view->setBackgroundColor(s.backgroundColor);
  view->setDefaultInterlineSpace(s.lineSpacingPct);
  std::string cssDir = stylesheetDirectory();
  std::string css = readFile(cssDir + "/epub.css");
  if (css.empty()) std::fprintf(stderr, "engine: warning: epub.css not found in %s\n", cssDir.c_str());
  impl_->baseCss = css;
  impl_->face = face;
  view->setStyleSheet(lString8(styleSheetFor(css, s, face).c_str()));
  view->Resize(w, h);
  if (!view->LoadDocument(path.c_str())) return false;
  impl_->view = std::move(view);
  impl_->w = w;
  impl_->h = h;
  impl_->cur = s;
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

void Engine::apply(int w, int h, const EngineSettings& s) {
  ER_LOCK;
  Impl& I = *impl_;
  if (!I.view) return;
  const EngineSettings& c = I.cur;
  bool same = w == I.w && h == I.h && s.fontFamily == c.fontFamily && s.fontSizePx == c.fontSizePx &&
              s.marginPx == c.marginPx && s.textColor == c.textColor && s.backgroundColor == c.backgroundColor &&
              s.lineSpacingPct == c.lineSpacingPct && s.justify == c.justify && s.forceFont == c.forceFont;
  if (same) return;
  ldomXPointer here;
  if (!I.stale) here = I.view->getBookmark();  // a stale layout has no meaningful position yet
  EngineSettings stored = s;
  if (s.fontFamily != c.fontFamily) {
    std::string face;
    if (registerFamily(s.fontFamily, &face) > 0) {
      I.view->setDefaultFontFace(lString8(face.c_str()));
      I.face = face;
    } else {
      stored.fontFamily = c.fontFamily;  // not installed: keep the current font
    }
  }
  if (s.fontSizePx != c.fontSizePx) I.view->setFontSize(s.fontSizePx);
  if (s.marginPx != c.marginPx) I.view->setPageMargins(lvRect(s.marginPx, s.marginPx, s.marginPx, s.marginPx));
  if (s.lineSpacingPct != c.lineSpacingPct) I.view->setDefaultInterlineSpace(s.lineSpacingPct);
  if (s.justify != c.justify || s.forceFont != c.forceFont || s.fontFamily != c.fontFamily)
    I.view->setStyleSheet(lString8(styleSheetFor(I.baseCss, stored, I.face).c_str()));
  if (s.textColor != c.textColor) I.view->setTextColor(s.textColor);
  if (s.backgroundColor != c.backgroundColor) I.view->setBackgroundColor(s.backgroundColor);
  if (w != I.w || h != I.h) I.view->Resize(w, h);
  I.w = w;
  I.h = h;
  I.cur = stored;
  I.stale = true;
  I.ensureLayout();
  if (!here.isNull()) I.view->goToBookmark(here);
  I.view->getCurPage();  // settle crengine's pending position now, or it would override the next goToPage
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

int Engine::pageOfPosition(const std::string& position) {
  ER_LOCK;
  if (!impl_->view || position.empty()) return -1;
  impl_->ensureLayout();
  ldomXPointer p = impl_->view->getDocument()->createXPointer(Utf8ToUnicode(lString8(position.c_str())));
  if (p.isNull()) return -1;
  return impl_->view->getBookmarkPage(p);
}

std::string Engine::pageSnippet(int maxChars) {
  ER_LOCK;
  if (!impl_->view || maxChars <= 0) return "";
  impl_->ensureLayout();
  lString32 text = impl_->view->getPageText(false);
  lString32 out;
  bool space = true;  // swallow leading whitespace
  for (int i = 0; i < text.length() && out.length() < maxChars; ++i) {
    lChar32 c = text[i];
    bool ws = c == ' ' || c == '\n' || c == '\r' || c == '\t' || c == 0x00A0;
    if (ws) {
      if (!space) out << lChar32(' ');
      space = true;
    } else {
      out << c;
      space = false;
    }
  }
  std::string s = toUtf8(out);
  while (!s.empty() && s.back() == ' ') s.pop_back();
  if (out.length() >= maxChars) s += "…";
  return s;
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
