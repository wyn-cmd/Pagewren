// SPDX-License-Identifier: GPL-3.0-or-later
#include "engine.h"

#include <fontconfig/fontconfig.h>

#include <algorithm>
#include <cstdio>
#include <fstream>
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
  int w = 0, h = 0;
  bool stale = true;  // layout out of date (new document or new viewport)
  void ensureLayout() {
    if (view && stale) { view->Render(); stale = false; }
  }
};

Engine::Engine() : impl_(new Impl) {}
Engine::~Engine() = default;

bool Engine::open(const std::string& path, int w, int h, const EngineSettings& s) {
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
  return true;
}

bool Engine::isOpen() const { return impl_->view != nullptr; }

void Engine::resize(int w, int h) {
  if (!impl_->view || (w == impl_->w && h == impl_->h)) return;
  impl_->w = w;
  impl_->h = h;
  impl_->stale = true;
  impl_->view->Resize(w, h);
}

int Engine::pageCount() {
  impl_->ensureLayout();
  return impl_->view ? impl_->view->getPageCount() : 0;
}
int Engine::currentPage() {
  impl_->ensureLayout();
  return impl_->view ? impl_->view->getCurPage() : 0;
}

bool Engine::nextPage() {
  if (!impl_->view) return false;
  impl_->ensureLayout();
  int before = impl_->view->getCurPage();
  impl_->view->doCommand(DCMD_PAGEDOWN, 1);
  return impl_->view->getCurPage() != before;
}

bool Engine::prevPage() {
  if (!impl_->view) return false;
  impl_->ensureLayout();
  int before = impl_->view->getCurPage();
  impl_->view->doCommand(DCMD_PAGEUP, 1);
  return impl_->view->getCurPage() != before;
}

void Engine::render(PageImage& out) {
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

std::string Engine::title() const { return impl_->view ? toUtf8(impl_->view->getTitle()) : ""; }
std::string Engine::author() const { return impl_->view ? toUtf8(impl_->view->getAuthors()) : ""; }

}  // namespace er
