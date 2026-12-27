// SPDX-License-Identifier: GPL-3.0-or-later
#include "prefs.h"

#include <algorithm>
#include <cmath>
#include <memory>
#include <string>
#include <vector>

#include "store.h"
#include "ui/combo_box.h"
#include "ui/dialog_window.h"
#include "ui/label.h"
#include "ui/slider.h"
#include "ui/switch.h"
#include "ui/theme.h"
#include "ui/view.h"
#include "ui/window.h"

namespace ui = cutefish::ui;

namespace {

class RowView : public ui::View {
 public:
  RowView(const std::string& title, std::unique_ptr<ui::View> control, double controlWidth = 180)
      : m_controlWidth(controlWidth) {
    m_label = addChild<ui::Label>(title);
    m_label->setVerticallyCentered(true);
    m_control = control.get();
    addChild(std::move(control));
  }

  ui::SizeF sizeHint() const override { return {360, 38}; }

 protected:
  void layout() override {
    double w = geometry().width;
    double h = geometry().height;
    double cw = std::min(m_controlWidth, w * 0.55);
    double ch = std::min(h, std::max(28.0, m_control->sizeHint().height));
    m_label->setGeometry({0, 0, std::max(0.0, w - cw - 12), h});
    m_control->setGeometry({w - cw, (h - ch) * 0.5, cw, ch});
  }

 private:
  ui::Label* m_label = nullptr;
  ui::View* m_control = nullptr;
  double m_controlWidth = 180;
};

class PrefsPanel : public ui::View {
 public:
  explicit PrefsPanel(er::Store* store) : m_store(store) {
    Prefs& p = prefs();

    auto theme = std::make_unique<ui::ComboBox>(std::vector<std::string>{"System", "Light", "Dark", "Sepia"});
    theme->setCurrentIndex(std::clamp(p.theme, 0, 3));
    theme->onActivated = [this](int idx) {
      prefs().theme = idx;
      prefs_changed(m_store);
    };
    m_rows.push_back(addChild<RowView>("Theme", std::move(theme), 170));

    std::vector<std::string> fonts;
    for (int i = 0; i < prefs_font_count(); ++i) fonts.push_back(prefs_font_label(i));
    auto font = std::make_unique<ui::ComboBox>(std::move(fonts));
    font->setCurrentIndex(std::clamp(p.fontChoice, 0, prefs_font_count() - 1));
    font->onActivated = [this](int idx) {
      prefs().fontChoice = idx;
      prefs_changed(m_store);
    };
    m_rows.push_back(addChild<RowView>("Font", std::move(font), 170));

    auto turns = std::make_unique<ui::ComboBox>(std::vector<std::string>{"None", "Slide", "Flip"});
    turns->setCurrentIndex(std::clamp(p.turnStyle, 0, 2));
    turns->onActivated = [this](int idx) {
      prefs().turnStyle = idx;
      prefs_changed(m_store);
    };
    m_rows.push_back(addChild<RowView>("Page turns", std::move(turns), 170));

    auto layoutBox = std::make_unique<ui::ComboBox>(std::vector<std::string>{"Automatic", "One page", "Two pages"});
    layoutBox->setCurrentIndex(std::clamp(p.pageLayout, 0, 2));
    layoutBox->onActivated = [this](int idx) {
      prefs().pageLayout = idx;
      prefs_changed(m_store);
    };
    m_rows.push_back(addChild<RowView>("Pages", std::move(layoutBox), 170));

    auto spacing = std::make_unique<ui::Slider>();
    spacing->setRange(100, 200);
    spacing->setStepSize(10);
    spacing->setValue(p.lineSpacing);
    spacing->setValueToolTip([](double v) { return std::to_string(int(std::lround(v))) + "%"; });
    spacing->onMoved = [this](double v) {
      prefs().lineSpacing = int(std::lround(v));
      prefs_changed(m_store);
    };
    m_rows.push_back(addChild<RowView>("Line spacing", std::move(spacing), 170));

    auto margin = std::make_unique<ui::Slider>();
    margin->setRange(16, 120);
    margin->setStepSize(8);
    margin->setValue(p.margin);
    margin->setValueToolTip([](double v) { return std::to_string(int(std::lround(v))) + " px"; });
    margin->onMoved = [this](double v) {
      prefs().margin = int(std::lround(v));
      prefs_changed(m_store);
    };
    m_rows.push_back(addChild<RowView>("Margins", std::move(margin), 170));

    auto justify = std::make_unique<ui::Switch>();
    justify->setChecked(p.justify);
    justify->onToggled = [this](bool on) {
      prefs().justify = on;
      prefs_changed(m_store);
    };
    m_rows.push_back(addChild<RowView>("Justify text", std::move(justify), 60));

    auto hyph = std::make_unique<ui::Switch>();
    hyph->setChecked(p.hyphenate);
    hyph->onToggled = [this](bool on) {
      prefs().hyphenate = on;
      prefs_changed(m_store);
    };
    m_rows.push_back(addChild<RowView>("Hyphenation", std::move(hyph), 60));

    auto adaptive = std::make_unique<ui::Switch>();
    adaptive->setChecked(p.adaptiveComicBg);
    adaptive->onToggled = [this](bool on) {
      prefs().adaptiveComicBg = on;
      prefs_changed(m_store);
    };
    m_rows.push_back(addChild<RowView>("Adaptive comic background", std::move(adaptive), 60));

    auto upd = std::make_unique<ui::Switch>();
    upd->setChecked(p.updateCheck);
    upd->onToggled = [this](bool on) {
      prefs().updateCheck = on;
      prefs_changed(m_store);
    };
    m_rows.push_back(addChild<RowView>("Check for updates", std::move(upd), 60));
  }

  ui::SizeF sizeHint() const override {
    double h = 0;
    for (auto* r : m_rows) h += r->sizeHint().height + 6;
    return {380, h};
  }

 protected:
  void layout() override {
    double y = 0;
    double w = geometry().width;
    for (auto* r : m_rows) {
      double rh = r->sizeHint().height;
      r->setGeometry({0, y, w, rh});
      y += rh + 6;
    }
  }

 private:
  er::Store* m_store = nullptr;
  std::vector<RowView*> m_rows;
};

struct PrefsState {
  std::unique_ptr<ui::DialogWindow> dialog;
};

PrefsState& state() {
  static PrefsState s;
  return s;
}

}  // namespace

void preferences_show(ui::Window* parent, er::Store* store) {
  auto dlg = std::make_unique<ui::DialogWindow>(parent, "Preferences", 440);
  dlg->setContent<PrefsPanel>(store);
  dlg->onClosed = [] { state().dialog.reset(); };
  state().dialog = std::move(dlg);
  state().dialog->show();
}
