// SPDX-License-Identifier: GPL-3.0-or-later
#include "engine.h"

#include <fontconfig/fontconfig.h>
#ifdef __GLIBC__
#include <malloc.h>
#endif
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <map>
#include <mutex>
#include <set>
#include <sstream>

#include "cbz.h"
#include "kf8.h"
#include "lvdocview.h"  // crengine: private to this layer
#include "epubfmt.h"
#include "hyphman.h"
#include "lvfntman.h"

namespace er {
namespace {

// Process-wide crengine setup. crengine needs its font manager before any LVDocView exists.
struct Globals {
  Globals() { ok = InitFontManager(lString8::empty_str); }
  ~Globals() { ShutdownFontManager(); }
  bool ok = false;
  std::set<std::string> registered;  // font files already given to crengine
  std::map<std::string, std::string> matchedFamilies;  // requested family -> matched fontconfig face name
};
Globals& globals() {
  static Globals g;
  return g;
}

// Register one family's regular/bold, roman/italic files with crengine; return how many are usable.
// `face` (optional) receives the real family name fontconfig matched, which is the name crengine knows.
int registerFamily(const std::string& family, std::string* face = nullptr) {
  Globals& g = globals();
  if (auto it = g.matchedFamilies.find(family); it != g.matchedFamilies.end()) {
    if (face && face->empty()) *face = it->second;
    return it->second.empty() ? 0 : 1;
  }
  if (!FcInit()) return 0;
  int added = 0;
  std::string matched;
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
        if (matched.empty() && FcPatternGetString(match, FC_FAMILY, 0, &fam) == FcResultMatch)
          matched = reinterpret_cast<const char*>(fam);
        std::string path(reinterpret_cast<const char*>(file));
        // Count fonts already registered by an earlier open too, or a second book would report "no font".
        if (g.registered.count(path)) {
          ++added;
        } else if (fontMan->RegisterFont(lString8(path.c_str()))) {
          g.registered.insert(path);
          ++added;
        }
      }
      if (match) FcPatternDestroy(match);
      FcPatternDestroy(pat);
    }
  }
  if (added > 0) {
    g.matchedFamilies[family] = matched;
    if (face && face->empty()) *face = matched;
  } else {
    g.matchedFamilies[family] = "";
  }
  return added;
}

// crengine's font manager and caches are process-global and not thread-safe.
std::recursive_mutex& crMutex() {
  static std::recursive_mutex m;
  return m;
}
std::string readFile(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  std::ostringstream ss;
  ss << in.rdbuf();
  return ss.str();
}

// AppImages mount at a random path, so look beside the binary first. For /usr/bin this resolves
// to the compiled-in datadir. Empty when /proc/self/exe is unavailable.
std::string stylesheetDirectoryNextToExecutable() {
  char buf[4096];
  ssize_t n = readlink("/proc/self/exe", buf, sizeof buf - 1);
  if (n <= 0) return {};
  std::string exe(buf, static_cast<size_t>(n));
  size_t slash = exe.rfind('/');
  if (slash == std::string::npos) return {};
  return exe.substr(0, slash) + "/../share/pagewren";
}

// Installed builds have the stylesheet in <datadir>/pagewren; a build tree does not, so fall
// back to the crengine checkout. Relocated installs win, then the datadir, then the checkout.
std::string stylesheetDirectory() {
  const std::string relative = stylesheetDirectoryNextToExecutable();
  for (const std::string& dir : {relative, std::string(ER_CSS_DIR), std::string(ER_CSS_DIR_SOURCE)}) {
    if (dir.empty()) continue;
    std::ifstream in(dir + "/epub.css");
    if (in.good()) return dir;
  }
  return ER_CSS_DIR;
}

std::string toUtf8(const lString32& s) { return UnicodeToUtf8(s).c_str(); }

// Hyphenation dictionaries (crengine's .pattern files, one per language) sit in hyph/ beside the stylesheet, with
// the same lookup order. Loaded once per process; without them no book is hyphenated.
void loadHyphenationDictionaries() {
  static bool loaded = false;
  if (loaded) return;
  loaded = true;
  const std::string relative = stylesheetDirectoryNextToExecutable();
  for (const std::string& dir : {relative, std::string(ER_CSS_DIR), std::string(ER_CSS_DIR_SOURCE)}) {
    if (dir.empty() || !std::ifstream(dir + "/hyph/languages.json").good()) continue;
    if (!HyphMan::initDictionaries(Utf8ToUnicode(lString8((dir + "/hyph/").c_str()))))
      std::fprintf(stderr, "engine: warning: hyphenation dictionaries did not load from %s\n", dir.c_str());
    return;
  }
  std::fprintf(stderr, "engine: warning: hyph/ dictionaries not found; hyphenation is off\n");
}

// The stylesheet crengine applies under the book's own CSS.
std::string styleSheetFor(const std::string& base, const EngineSettings& s, const std::string& face) {
  std::string css = base;
  // A spread starts on an even page, so a blank page ahead of the text puts the first real page on the right.
  // Filler pages around a spread-wide image (see settleWide) exist only in a spread.
  css += "\nerfill { display: none; }\n";
  if (s.spread) {
    css += "\nDocFragment:first-of-type > body::before { content: \"\\00A0\"; display: block; page-break-after: always; }\n";
    css += "img.er-wide { display: block; page-break-before: always; page-break-after: always; }\n";
    css += "erfill.post, erfill.pre-on { display: block; page-break-before: always; page-break-after: always; }\n";
  }
  if (s.justify) css += "\nbody, p, div { text-align: justify; }\n";
  // Hyphenation follows the setting even where the book asks for hyphens: none, or says nothing.
  css += s.hyphenate ? "\nbody, body * { hyphens: auto !important; }\n" : "\nbody, body * { hyphens: none !important; }\n";
  if (s.forceFont && !face.empty()) css += "\nbody, body * { font-family: \"" + face + "\" !important; }\n";
  // A book that paints its own page (Project Gutenberg sets body { background-color: white; color: black })
  // would defeat a dark or sepia theme. For any non-white page colour the theme wins: element backgrounds are
  // cleared and text takes the theme colour. A white page keeps the book's own styling.
  if ((s.backgroundColor & 0xFFFFFF) != 0xFFFFFF) {
    char buf[160];
    std::snprintf(buf, sizeof buf, "\nbody, body * { background-color: transparent !important; color: #%06X !important; }\n",
                  unsigned(s.textColor & 0xFFFFFF));
    css += buf;
  }
  return css;
}

}  // namespace

// An image wide enough to deserve both pages of a spread. Around it the document gets two filler elements
// (erfill, a name no book uses, so saved positions keep their paths): "post" is the blank right page, and
// "pre" is switched on when the image would otherwise land on a right page.
struct WideImage {
  ldomXPointer img, pre;
  bool preOn = false;
  int page = -1;  // page of the image in the current spread layout
};

constexpr int kWideMinWidth = 900;     // natural size of an image that counts as spread-wide ...
constexpr int kWideMinHeight = 400;
constexpr double kWideAspect = 1.3;    // ... and its width over height

namespace {

// What of an Engine must be destroyed under the lock. `wide` points into the document, so it goes first.
struct Retired {
  std::unique_ptr<LVDocView> view;
  std::vector<WideImage> wide;
};

std::mutex& retiredMutex() {
  static std::mutex m;
  return m;
}

// Documents whose Engine was destroyed but which are not yet freed. The list itself is never freed, so nothing
// in it is torn down after crengine's font manager at exit.
std::vector<std::unique_ptr<Retired>>& retired() {
  static auto* list = new std::vector<std::unique_ptr<Retired>>;
  return *list;
}

// Gives freed heap back to the system. glibc would otherwise keep the megabytes that parsing and layout, or a closed
// book, leave behind.
void trimHeap() {
#ifdef __GLIBC__
  malloc_trim(0);
#endif
}

// Frees the retired documents if the crengine lock can be had without waiting.
void reapRetired() {
  bool freed = false;
  for (;;) {
    {
      std::lock_guard<std::mutex> g(retiredMutex());
      if (retired().empty()) break;
    }
    // Whoever holds the lock calls here again on releasing it.
    std::unique_lock<std::recursive_mutex> cr(crMutex(), std::try_to_lock);
    if (!cr.owns_lock()) break;
    std::vector<std::unique_ptr<Retired>> dead;
    {
      std::lock_guard<std::mutex> g(retiredMutex());
      dead.swap(retired());
    }
    dead.clear();
    freed = true;
  }
  if (freed) trimHeap();
}

// Holds the crengine lock for one call, then frees what was retired meanwhile.
struct CrLock {
  CrLock() { crMutex().lock(); }
  ~CrLock() {
    crMutex().unlock();
    reapRetired();
  }
};
#define ER_LOCK CrLock er_lock

}  // namespace

struct Engine::Impl {
  std::unique_ptr<LVDocView> view;
  int w = 0, h = 0;
  EngineSettings cur;
  std::string baseCss, face;
  bool stale = true;  // layout out of date (new document or new viewport)
  bool scanned = false;  // wide images found and their filler elements inserted
  bool imageOnly = false;
  std::vector<WideImage> wide;

  void ensureLayout() {
    if (!view || !stale) return;
    if (cur.spread && !scanned) scanWide();
    view->Render();
    stale = false;
    if (!wide.empty()) settleWide();
    trimHeap();  // whole-book work, so the few milliseconds this takes do not show
  }

  void relayout() {
    view->getDocument()->forceReinitStyles();
    view->requestRender();
    view->Render();
  }

  static void collectImages(ldomNode* n, std::vector<ldomNode*>& out) {
    if (!n || !n->isElement()) return;
    if (n->getNodeName() == lString32("img")) out.push_back(n);
    for (int i = 0, c = n->getChildCount(); i < c; ++i) collectImages(n->getChildNode(i), out);
  }

  static bool hasVisibleText(ldomNode* n) {
    if (!n) return false;
    if (n->isText()) {
      lString32 t = n->getText();
      for (int i = 0; i < t.length(); ++i) {
        lChar32 c = t[i];
        if (c != ' ' && c != '\n' && c != '\r' && c != '\t' && c != 0x00A0) return true;
      }
      return false;
    }
    if (!n->isElement()) return false;
    lString32 name = n->getNodeName();
    if (name == lString32("erfill") || name == lString32("head") || name == lString32("title") ||
        name == lString32("style") || name == lString32("stylesheet") || name == lString32("description") ||
        name == lString32("script"))
      return false;
    for (int i = 0, c = n->getChildCount(); i < c; ++i)
      if (hasVisibleText(n->getChildNode(i))) return true;
    return false;
  }

  // Finds the wide images once and gives each its filler elements.
  void scanWide() {
    scanned = true;
    ldomDocument* doc = view->getDocument();
    std::vector<ldomNode*> imgs;
    collectImages(doc->getRootNode(), imgs);
    lUInt16 fill = doc->getElementNameIndex(U"erfill"), cls = doc->getAttrNameIndex(U"class");
    for (ldomNode* img : imgs) {
      LVImageSourceRef src = img->getObjectImageSource();
      if (src.isNull()) continue;
      int iw = src->GetWidth(), ih = src->GetHeight();
      if (iw < kWideMinWidth || ih < kWideMinHeight || double(iw) < kWideAspect * ih) continue;
      ldomNode* parent = img->getParentNode();
      if (!parent) continue;
      img->setAttributeValue(LXML_NS_NONE, cls, U"er-wide");
      int at = img->getNodeIndex();
      ldomNode* post = parent->insertChildElement(at + 1, LXML_NS_NONE, fill);
      post->setAttributeValue(LXML_NS_NONE, cls, U"post");
      post->insertChildText(lString32(U"\x00A0"));
      ldomNode* pre = parent->insertChildElement(at, LXML_NS_NONE, fill);
      pre->setAttributeValue(LXML_NS_NONE, cls, U"pre");
      pre->insertChildText(lString32(U"\x00A0"));
      WideImage wi;
      wi.img = ldomXPointer(img, 0);
      wi.pre = ldomXPointer(pre, 0);
      wide.push_back(wi);
    }
  }

  void setPre(WideImage& wi, bool on) {
    ldomDocument* doc = view->getDocument();
    wi.pre.getNode()->setAttributeValue(LXML_NS_NONE, doc->getAttrNameIndex(U"class"), on ? U"pre-on" : U"pre");
    wi.preOn = on;
  }

  // A wide image takes a left page and its blank right page. The pages between the images do not depend on
  // the fillers (each filler and image is set off by hard breaks), so one layout without the "pre" fillers
  // tells which images are on a right page, and one more with them settles it.
  void settleWide() {
    if (!cur.spread) {
      for (auto& wi : wide) wi.page = -1;
      return;
    }
    bool reset = false;
    for (auto& wi : wide)
      if (wi.preOn) { setPre(wi, false); reset = true; }
    if (reset) relayout();
    int shift = 0;
    bool any = false;
    for (auto& wi : wide) {
      int p = view->getBookmarkPage(wi.img, true);
      if (p >= 0 && (p + shift) % 2 != 0) { setPre(wi, true); ++shift; any = true; }
    }
    if (any) relayout();
    for (auto& wi : wide) wi.page = view->getBookmarkPage(wi.img, true);
  }

  const WideImage* wideAt(int page) const {
    if (!cur.spread) return nullptr;
    for (auto& wi : wide)
      if (wi.page == page && page % 2 == 0) return &wi;
    return nullptr;
  }
};

Engine::Engine() : impl_(new Impl) {}
// Destroying a view touches crengine's shared state, so it needs the lock. Closing a window must not wait for
// another book's layout, so the document is queued and freed by whoever can take the lock.
Engine::~Engine() {
  if (!impl_->view) return;
  auto dead = std::make_unique<Retired>();
  dead->view = std::move(impl_->view);
  dead->wide = std::move(impl_->wide);
  {
    std::lock_guard<std::mutex> g(retiredMutex());
    retired().push_back(std::move(dead));
  }
  reapRetired();
}

bool Engine::open(const std::string& path, int w, int h, const EngineSettings& s) {
  ER_LOCK;
  if (!globals().ok || w <= 0 || h <= 0) return false;
  loadHyphenationDictionaries();
  EngineSettings stored = s;
  std::string face;
  if (registerFamily(s.fontFamily, &face) == 0) {
    face.clear();
    if (registerFamily("serif", &face) == 0) {
      std::fprintf(stderr, "engine: no usable font found\n");
      return false;
    }
    stored.fontFamily = "serif";
  }
  auto view = std::make_unique<LVDocView>(32, true);
  view->setViewMode(DVM_PAGES, stored.spread ? 2 : 1);
  view->setVisiblePageCount(stored.spread ? 2 : 1, false);  // false: crengine's own "is the window wide enough" check is the UI's job
  view->setPageHeaderInfo(0);  // no header/status line: the UI owns all chrome
  view->setPageMargins(lvRect(stored.marginPx, stored.marginPx, stored.marginPx, stored.marginPx));
  view->setDefaultFontFace(lString8(face.c_str()));
  view->setFontSize(stored.fontSizePx);
  view->setTextColor(stored.textColor);
  view->setBackgroundColor(stored.backgroundColor);
  view->setDefaultInterlineSpace(stored.lineSpacingPct);
  std::string cssDir = stylesheetDirectory();
  std::string css = readFile(cssDir + "/epub.css");
  if (css.empty()) std::fprintf(stderr, "engine: warning: epub.css not found in %s\n", cssDir.c_str());
  view->setStyleSheet(lString8(styleSheetFor(css, stored, face).c_str()));
  view->Resize(w, h);
  // CBZ comics and KF8 books (AZW3) are converted to cached EPUBs first; anything else opens as it is.
  std::string resolved = cbzResolve(path);
  if (resolved == path) resolved = kf8Resolve(path);
  if (!view->LoadDocument(resolved.c_str())) return false;
  // For image-only books (comics and CBZ), let images scale up smoothly to fill the page instead of
  // capping inline images to the font size. Text books keep the default so inline icons stay small.
  bool imageOnly = !Impl::hasVisibleText(view->getDocument()->getRootNode());
  if (imageOnly) {
    view->setPageMargins(lvRect(0, 0, 0, 0));
    view->propApply(lString8(PROP_IMG_SCALING_ZOOMIN_INLINE_MODE), lString32(U"2"));
    view->propApply(lString8(PROP_IMG_SCALING_ZOOMIN_INLINE_SCALE), lString32(U"3"));
    view->propApply(lString8(PROP_IMG_SCALING_ZOOMIN_BLOCK_MODE), lString32(U"2"));
    view->propApply(lString8(PROP_IMG_SCALING_ZOOMIN_BLOCK_SCALE), lString32(U"3"));
  }
  impl_->view = std::move(view);
  impl_->baseCss = std::move(css);
  impl_->face = std::move(face);
  impl_->w = w;
  impl_->h = h;
  impl_->cur = stored;
  impl_->stale = true;
  impl_->scanned = false;
  impl_->imageOnly = imageOnly;
  impl_->wide.clear();
  return true;
}

bool Engine::isOpen() const { return impl_->view != nullptr; }

void Engine::resize(int w, int h) {
  ER_LOCK;
  if (!impl_->view || w <= 0 || h <= 0 || (w == impl_->w && h == impl_->h)) return;
  impl_->w = w;
  impl_->h = h;
  impl_->stale = true;
  impl_->view->Resize(w, h);
}

void Engine::apply(int w, int h, const EngineSettings& s) {
  ER_LOCK;
  Impl& I = *impl_;
  if (!I.view || w <= 0 || h <= 0) return;
  const EngineSettings& c = I.cur;
  bool same = w == I.w && h == I.h && s.fontFamily == c.fontFamily && s.fontSizePx == c.fontSizePx &&
              s.marginPx == c.marginPx && s.textColor == c.textColor && s.backgroundColor == c.backgroundColor &&
              s.lineSpacingPct == c.lineSpacingPct && s.justify == c.justify && s.forceFont == c.forceFont &&
              s.spread == c.spread && s.hyphenate == c.hyphenate;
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
  if (s.spread != c.spread) I.view->setVisiblePageCount(s.spread ? 2 : 1, false);
  if (s.fontSizePx != c.fontSizePx) I.view->setFontSize(s.fontSizePx);
  int effMargin = I.imageOnly ? 0 : s.marginPx;
  int curMargin = I.imageOnly ? 0 : c.marginPx;
  if (effMargin != curMargin) I.view->setPageMargins(lvRect(effMargin, effMargin, effMargin, effMargin));
  if (s.lineSpacingPct != c.lineSpacingPct) I.view->setDefaultInterlineSpace(s.lineSpacingPct);
  if (stored.justify != c.justify || stored.spread != c.spread || stored.forceFont != c.forceFont ||
      stored.fontFamily != c.fontFamily || stored.textColor != c.textColor ||
      stored.backgroundColor != c.backgroundColor || stored.hyphenate != c.hyphenate)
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

// Sizes `out` for a w x h page. crengine draws straight into it, so no second buffer is kept per book.
static void sizeImage(PageImage& out, int w, int h) {
  out.width = w;
  out.height = h;
  out.stride = w * 4;
  out.pixels.resize(static_cast<size_t>(out.stride) * h);
}

void Engine::render(PageImage& out) {
  ER_LOCK;
  if (!impl_->view || impl_->w <= 0 || impl_->h <= 0) return;
  impl_->ensureLayout();
  sizeImage(out, impl_->w, impl_->h);
  LVColorDrawBuf buf(impl_->w, impl_->h, out.pixels.data(), 32);
  buf.setSmoothScalingImages(true);  // smooth resampling instead of nearest-neighbor
  impl_->view->Draw(buf, false);
  if (const WideImage* wi = impl_->wideAt(impl_->view->getCurPage(true))) {
    // A spread-wide image: replace the two pages with the image, fitted inside the margins.
    if (ldomNode* node = wi->img.getNode()) {
      LVImageSourceRef src = node->getObjectImageSource();
      if (!src.isNull() && src->GetWidth() > 0 && src->GetHeight() > 0) {
        int m = impl_->cur.marginPx, aw = std::max(1, impl_->w - 2 * m), ah = std::max(1, impl_->h - 2 * m);
        double k = std::min(double(aw) / src->GetWidth(), double(ah) / src->GetHeight());
        int dw = std::max(1, int(src->GetWidth() * k)), dh = std::max(1, int(src->GetHeight() * k));
        buf.FillRect(0, 0, impl_->w, impl_->h, impl_->cur.backgroundColor);
        buf.Draw(src, (impl_->w - dw) / 2, (impl_->h - dh) / 2, dw, dh, true);
      }
    }
  }
  if (impl_->cur.spread && !impl_->wideAt(impl_->view->getCurPage(true))) {
    // A grey line down the middle, with a faint shadow either side, so two pages read as an open book.
    auto mix = [&](double a) {  // the text colour over the background, a = how much text
      uint32_t t = impl_->cur.textColor, b = impl_->cur.backgroundColor, out = 0;
      for (int sh = 16; sh >= 0; sh -= 8) {
        double c = double((b >> sh) & 255) * (1 - a) + double((t >> sh) & 255) * a;
        out |= uint32_t(c + 0.5) << sh;
      }
      return out;
    };
    int mid = impl_->w / 2, thick = std::max(1, impl_->h / 600), reach = std::max(8, impl_->w / 70);
    for (int d = 0; d < reach; ++d) {
      uint32_t c = mix(0.07 * (1.0 - double(d) / reach));
      buf.FillRect(mid - thick / 2 - d - 1, 0, mid - thick / 2 - d, impl_->h, c);
      buf.FillRect(mid - thick / 2 + thick + d, 0, mid - thick / 2 + thick + d + 1, impl_->h, c);
    }
    buf.FillRect(mid - thick / 2, 0, mid - thick / 2 + thick, impl_->h, mix(0.28));
  }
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

namespace {

// Collapses runs of whitespace (including line breaks the range text keeps) to single spaces.
std::string collapseSpaces(const lString32& text, int maxChars = -1, bool* truncated = nullptr) {
  lString32 out;
  bool space = true;  // swallow leading whitespace
  int i = 0;
  for (; i < text.length() && (maxChars < 0 || out.length() < maxChars); ++i) {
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
  if (truncated) {
    *truncated = false;
    for (; i < text.length(); ++i) {
      lChar32 c = text[i];
      if (!(c == ' ' || c == '\n' || c == '\r' || c == '\t' || c == 0x00A0)) {
        *truncated = true;
        break;
      }
    }
  }
  std::string s = toUtf8(out);
  while (!s.empty() && s.back() == ' ') s.pop_back();
  return s;
}

std::string tidyText(const lString32& text) { return collapseSpaces(text); }

}  // namespace

std::string Engine::pageSnippet(int maxChars) {
  ER_LOCK;
  if (!impl_->view || maxChars <= 0) return "";
  impl_->ensureLayout();
  bool truncated = false;
  std::string s = collapseSpaces(impl_->view->getPageText(false), maxChars, &truncated);
  if (truncated) s += "…";
  return s;
}

namespace {

bool fillRange(ldomXRange& r, er::TextRange& out) {
  if (r.isNull()) return false;
  out.start = toUtf8(r.getStart().toString());
  out.end = toUtf8(r.getEnd().toString());
  out.text = tidyText(r.getRangeText());
  return !out.start.empty() && !out.end.empty() && !out.text.empty();
}

}  // namespace

namespace {

// The word under a window point. A strict lookup needs the point to be on text; a lenient one also accepts
// margins and gaps (the nearest text). A drag end tries the lenient one first and falls back to the strict
// one if that finds no word.
bool wordRangeAt(LVDocView* view, int x, int y, bool lenientFirst, ldomXRange& word) {
  for (int pass = 0; pass < 2; ++pass) {
    bool strict = lenientFirst ? pass == 1 : pass == 0;
    ldomXPointer p = view->getNodeByPoint(lvPoint(x, y), strict, true);
    if (!p.isNull() && ldomXRange::getWordRange(word, p)) return true;
  }
  return false;
}

}  // namespace

bool Engine::wordAt(int x, int y, TextRange& out) {
  ER_LOCK;
  if (!impl_->view) return false;
  impl_->ensureLayout();
  ldomXPointer p = impl_->view->getNodeByPoint(lvPoint(x, y), true, true);
  if (p.isNull()) return false;
  ldomXRange word;
  if (!ldomXRange::getWordRange(word, p)) return false;
  return fillRange(word, out);
}

bool Engine::selectBetween(int x1, int y1, int x2, int y2, TextRange& out) {
  ER_LOCK;
  if (!impl_->view) return false;
  impl_->ensureLayout();
  auto hasWordAt = [&](int x, int y) {
    ldomXPointer p = impl_->view->getNodeByPoint(lvPoint(x, y), true, true);
    ldomXRange w;
    return !p.isNull() && ldomXRange::getWordRange(w, p);
  };
  if (!hasWordAt(x1, y1) && !hasWordAt(x2, y2)) return false;
  ldomXRange wa, wb;
  if (!wordRangeAt(impl_->view.get(), x1, y1, true, wa) || !wordRangeAt(impl_->view.get(), x2, y2, true, wb)) return false;
  // Whole words at both ends, whichever order the points came in.
  ldomXRange r(wa.getStart(), wb.getEnd());
  if (r.isNull()) r = ldomXRange(wb.getStart(), wa.getEnd());
  return fillRange(r, out);
}

std::vector<Rect> Engine::rangeRects(const std::string& start, const std::string& end) {
  ER_LOCK;
  std::vector<Rect> out;
  if (!impl_->view || start.empty() || end.empty()) return out;
  impl_->ensureLayout();
  ldomDocument* doc = impl_->view->getDocument();
  ldomXPointer a = doc->createXPointer(Utf8ToUnicode(lString8(start.c_str())));
  ldomXPointer b = doc->createXPointer(Utf8ToUnicode(lString8(end.c_str())));
  if (a.isNull() || b.isNull()) return out;
  ldomXRange r(a, b);
  if (r.isNull()) return out;
  LVArray<lvRect> rects;
  r.getSegmentRects(rects);
  for (int i = 0; i < rects.length(); ++i) {
    lvPoint tl(rects[i].left, rects[i].top), br(rects[i].right, rects[i].bottom);
    if (!impl_->view->docToWindowPoint(tl) || !impl_->view->docToWindowPoint(br, true)) continue;  // not on this page
    if (br.x <= tl.x || br.y <= tl.y) continue;
    out.push_back({tl.x, tl.y, br.x - tl.x, br.y - tl.y});
  }
  return out;
}

int Engine::pageOfRange(const std::string& start, const std::string&) { return pageOfPosition(start); }

bool Engine::findText(const std::string& pattern, const std::string& from, bool forward, bool caseInsensitive, TextRange& out) {
  ER_LOCK;
  if (!impl_->view || pattern.empty()) return false;
  impl_->ensureLayout();
  ldomDocument* doc = impl_->view->getDocument();
  ldomXRange whole(doc->getRootNode(), true);  // the end sits on the last text, so a backward search can start there
  ldomXPointer begin = whole.getStart(), finish = whole.getEnd();
  if (!from.empty()) {
    ldomXPointer p = doc->createXPointer(Utf8ToUnicode(lString8(from.c_str())));
    if (p.isNull()) return false;
    (forward ? begin : finish) = p;
  }
  ldomXRange scope(begin, finish);
  if (scope.isNull()) return false;
  // Folding that makes a search forgiving of typographic variants, and matches across inline markup
  // (an <i> in the middle of a word still matches).
  const lUInt32 flags = LDOM_FIND_TEXT_MATCH_ACROSS_TEXT_NODES | LDOM_FIND_TEXT_COLLAPSE_CONSECUTIVE_SPACES |
                        LDOM_FIND_TEXT_FOLD_SPACES | LDOM_FIND_TEXT_FOLD_APOSTROPHES;
  ldomXRangeList found;
  if (!scope.findText(Utf8ToUnicode(lString8(pattern.c_str())), caseInsensitive, !forward, found, 1, 0, -1, false,
                      false, flags))
    return false;
  return found.length() > 0 && fillRange(*found[0], out);
}

namespace {

// A short marker that reads as a note reference: "1", "[12]", "*", "†", "a". Two letters in a row ("Index", "Notes")
// are a word, so that link jumps instead of showing a note.
bool looksLikeNoteMarker(const std::string& text) {
  if (text.empty() || text.size() > 10) return false;
  for (size_t i = 0; i + 1 < text.size(); ++i)
    if (std::isalpha(static_cast<unsigned char>(text[i])) && std::isalpha(static_cast<unsigned char>(text[i + 1]))) return false;
  return true;
}

constexpr size_t kMaxNoteChars = 1500;  // a longer destination is a chapter or section, not a note

// The text a footnote link points at: the destination element, or the block holding it when the destination is
// an empty anchor. Empty if there is none or it is too long to be a note.
std::string noteTextAt(ldomNode* dest) {
  for (int depth = 0; dest && depth < 4; ++depth, dest = dest->getParentNode()) {
    std::string t = tidyText(dest->getText(' '));
    if (t.size() > kMaxNoteChars) return "";
    if (!t.empty()) return t;
  }
  return "";
}

}  // namespace

bool Engine::linkAt(int x, int y, LinkTarget& out) {
  ER_LOCK;
  out = LinkTarget();
  if (!impl_->view) return false;
  impl_->ensureLayout();
  LVDocView* view = impl_->view.get();
  ldomXPointer p = view->getNodeByPoint(lvPoint(x, y), true, false);
  if (p.isNull()) return false;
  ldomXPointer a;
  lString32 href = p.getHRef(a);
  if (href.empty()) return false;
  ldomNode* an = a.getNode();
  if (an) out.text = tidyText(an->getText(' '));
  if (href[0] == '#') {
    // The importer rewrites links between a book's files to "#<file>_ <id>", so every internal link is an id lookup.
    ldomDocument* doc = view->getDocument();
    lString32 id = href.substr(1);
    ldomNode* dest = id.empty() ? nullptr : doc->getNodeById(doc->getAttrValueIndex(id.c_str()));
    if (!dest) {
      lString32 decoded = DecodeHTMLUrlString(id);
      if (decoded != id) dest = doc->getNodeById(doc->getAttrValueIndex(decoded.c_str()));
    }
    if (!dest) return false;
    out.position = toUtf8(ldomXPointer(dest, 0).toString());
    if (out.position.empty()) return false;
    if (looksLikeNoteMarker(out.text) || out.text.empty()) out.note = noteTextAt(dest);
  } else {
    int colon = href.pos(":");
    int slash = href.pos("/");
    if (colon <= 0 || (slash >= 0 && slash < colon)) return false;  // a relative link the importer could not place
    out.external = true;
    out.url = toUtf8(href);
  }
  // Where it is: the line box of the link that holds the point, or the point itself.
  out.rect = {x, y, 1, 1};
  if (an) {
    ldomXRange r(an, true);
    LVArray<lvRect> rects;
    r.getSegmentRects(rects);
    bool placed = false;
    for (int i = 0; i < rects.length(); ++i) {
      lvPoint tl(rects[i].left, rects[i].top), br(rects[i].right, rects[i].bottom);
      if (!view->docToWindowPoint(tl) || !view->docToWindowPoint(br, true)) continue;
      if (br.x <= tl.x || br.y <= tl.y) continue;
      bool inside = x >= tl.x && x < br.x && y >= tl.y && y < br.y;
      if (inside || !placed) out.rect = {tl.x, tl.y, br.x - tl.x, br.y - tl.y};
      placed = placed || inside;
      if (inside) break;
    }
  }
  return true;
}

bool Engine::rangeToPoint(const std::string& fixed, int x, int y, TextRange& out) {
  ER_LOCK;
  if (!impl_->view || fixed.empty()) return false;
  impl_->ensureLayout();
  ldomDocument* doc = impl_->view->getDocument();
  ldomXPointer anchor = doc->createXPointer(Utf8ToUnicode(lString8(fixed.c_str())));
  if (anchor.isNull()) return false;
  ldomXRange word;
  if (!wordRangeAt(impl_->view.get(), x, y, false, word)) return false;  // a point on text: strict lookup first
  ldomXPointer wordStart = word.getStart(), wordEnd = word.getEnd();
  // The word begins before the fixed end (or at it): run from its start to the end, widened to the whole
  // word when the fixed end falls inside it. Otherwise the word lies after the fixed end.
  ldomXRange r(wordStart, anchor);
  if (r.isNull()) {
    r = ldomXRange(anchor, wordEnd);
  } else if (!ldomXRange(anchor, wordEnd).isNull()) {
    r = ldomXRange(wordStart, wordEnd);
  }
  return fillRange(r, out);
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

namespace {

// Whether the EPUB behind `arc` lists at least one chapter that its manifest knows. A metadata-only load skips this
// check, and a book without one does not open.
bool hasSpine(LVContainerRef arc) {
  if (arc.isNull()) return false;
  LVStreamRef opf = arc->OpenStream(EpubGetRootFilePath(arc).c_str(), LVOM_READ);
  if (opf.isNull()) return false;
  std::unique_ptr<ldomDocument> doc(LVParseXMLStream(opf));
  if (!doc) return false;
  ldomNode* manifest = doc->nodeFromXPath(lString32("package/manifest"));
  ldomNode* spine = doc->nodeFromXPath(lString32("package/spine"));
  if (!manifest || !spine) return false;
  std::set<std::string> items;
  for (int i = 0, n = manifest->getChildCount(); i < n; ++i) {
    ldomNode* item = manifest->getChildNode(i);
    if (!item->isElement() || item->getAttributeValue("href").empty()) continue;
    std::string id = toUtf8(item->getAttributeValue("id"));
    if (!id.empty()) items.insert(id);
  }
  for (int i = 0, n = spine->getChildCount(); i < n; ++i) {
    ldomNode* ref = spine->getChildNode(i);
    if (ref->isElement() && items.count(toUtf8(ref->getAttributeValue("idref")))) return true;
  }
  return false;
}

// Loads only the title, author, series and cover reference of an EPUB, not its chapters. Returns null if the file is another format or something looks wrong, so the caller opens it in full.
std::unique_ptr<LVDocView> loadMetadata(const std::string& path) {
  if (!globals().ok || registerFamily("serif") == 0) return nullptr;
  std::string resolved = cbzResolve(path);
  if (resolved == path) resolved = kf8Resolve(path);
  auto view = std::make_unique<LVDocView>(32, true);
  if (!view->LoadDocument(resolved.c_str(), true)) return nullptr;
  if (view->getDocFormat() != doc_format_epub || !hasSpine(view->getDocument()->getContainer())) return nullptr;
  return view;
}

}  // namespace

bool Engine::readInfo(const std::string& path, int thumbW, int thumbH, BookInfo& out) {
  out = BookInfo();
  Engine e;
  ER_LOCK;
  e.impl_->view = loadMetadata(path);
  if (!e.impl_->view && !e.open(path, 600, 800)) return false;
  out.title = e.title();
  out.author = e.author();
  out.series = e.series();
  out.seriesIndex = out.series.empty() ? 0 : e.seriesIndex();
  LVStreamRef stream = e.impl_->view->getCoverPageImageStream();
  if (thumbW <= 0 || thumbH <= 0) return true;
  if (!stream.isNull()) {
    LVImageSourceRef img = LVCreateStreamCopyImageSource(stream);
    if (!img.isNull()) {
      int iw = img->GetWidth(), ih = img->GetHeight();
      if (iw > 0 && ih > 0) {
        double k = std::min(double(thumbW) / iw, double(thumbH) / ih);
        if (k > 1) k = 1;  // never upscale
        int w = std::max(1, int(iw * k)), h = std::max(1, int(ih * k));
        sizeImage(out.cover, w, h);
        LVColorDrawBuf buf(w, h, out.cover.pixels.data(), 32);
        buf.setSmoothScalingImages(true);
        buf.Clear(0xFFFFFF);
        buf.Draw(img, 0, 0, w, h, true);
        out.hasCover = true;
        return true;
      }
    }
  }
  // Fallback for image-only books and CBZ archives whose metadata stream did not expose a cover image.
  if (e.open(path, thumbW, thumbH)) {
    EngineSettings cs;
    cs.marginPx = 0;
    e.apply(thumbW, thumbH, cs);
    if (e.isImageOnly()) {
      e.render(out.cover);
      out.hasCover = !out.cover.pixels.empty();
    }
  }
  return true;
}

bool Engine::isImageOnly() const {
  ER_LOCK;
  return impl_->imageOnly;
}

std::string Engine::title() const {
  ER_LOCK;
  return impl_->view ? toUtf8(impl_->view->getTitle()) : "";
}
std::string Engine::author() const {
  ER_LOCK;
  return impl_->view ? toUtf8(impl_->view->getAuthors()) : "";
}
std::string Engine::series() const {
  ER_LOCK;
  return impl_->view ? toUtf8(impl_->view->getSeriesName()) : "";
}
double Engine::seriesIndex() const {
  ER_LOCK;
  if (!impl_->view || impl_->view->getSeriesName().empty()) return 0;
  // The raw string, not LVDocView::getSeriesNumber(): that one is an int, and EPUB 3 group-position (like Calibre's
  // series_index) may be "1.5".
  std::string s = toUtf8(impl_->view->getDocProps()->getStringDef(DOC_PROP_SERIES_NUMBER));
  const char* p = s.data();
  const char* end = p + s.size();
  while (p < end && std::isspace(static_cast<unsigned char>(*p))) ++p;
  double v = 0;
  auto [ptr, ec] = std::from_chars(p, end, v);
  return ec == std::errc{} && ptr != p && v > 0 && v < 100000 ? v : 0;
}

}  // namespace er
