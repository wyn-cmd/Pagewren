// SPDX-License-Identifier: GPL-3.0-or-later
#include "statistics.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "prefs.h"
#include "store.h"
#include "ui/dialog_window.h"
#include "ui/label.h"
#include "ui/painter.h"
#include "ui/theme.h"
#include "ui/view.h"
#include "ui/window.h"

namespace ui = cutefish::ui;

namespace {

std::string formatDuration(int64_t seconds) {
  if (seconds < 60) return "-";
  int64_t mins = seconds / 60;
  int64_t hours = mins / 60;
  mins %= 60;
  char buf[64];
  if (hours > 0) std::snprintf(buf, sizeof buf, "%lldh %lldm", (long long)hours, (long long)mins);
  else std::snprintf(buf, sizeof buf, "%lldm", (long long)mins);
  return buf;
}

class StatCard : public ui::View {
 public:
  StatCard(const std::string& label, const std::string& value) {
    m_value = addChild<ui::Label>(value);
    m_value->setFontSize(22);
    m_value->setWeight(600);
    m_value->setTextAlignment(ui::Label::TextAlignment::Center);
    m_label = addChild<ui::Label>(label);
    m_label->setFontSize(12);
    m_label->setTextAlignment(ui::Label::TextAlignment::Center);
    m_label->setColor(ui::ColorId::DisabledText);
  }

  ui::SizeF sizeHint() const override { return {120, 68}; }

 protected:
  void paint(ui::Painter& p) override {
    const auto& th = ui::Theme::current();
    p.fillRoundedRect(localRect(), 10, th.secondBackground);
  }

  void layout() override {
    double w = geometry().width;
    m_value->setGeometry({8, 12, std::max(0.0, w - 16), 28});
    m_label->setGeometry({8, 42, std::max(0.0, w - 16), 18});
  }

 private:
  ui::Label* m_value = nullptr;
  ui::Label* m_label = nullptr;
};

class DailyChartView : public ui::View {
 public:
  explicit DailyChartView(std::vector<er::Store::ReadingDay> days) : m_days(std::move(days)) {}

  ui::SizeF sizeHint() const override { return {460, 130}; }

 protected:
  void paint(ui::Painter& p) override {
    const auto& th = ui::Theme::current();
    ui::RectF r = localRect();
    p.fillRoundedRect(r, 10, th.secondBackground);
    if (m_days.empty()) return;

    int64_t maxSec = 60;
    for (const auto& d : m_days) maxSec = std::max(maxSec, d.seconds);

    double padX = 14;
    double padTop = 18;
    double padBottom = 16;
    double usableW = std::max(1.0, r.width - 2 * padX);
    double usableH = std::max(1.0, r.height - padTop - padBottom);
    size_t n = m_days.size();
    double slotW = usableW / double(n);
    double barW = std::max(2.0, slotW * 0.68);
    ui::Color accent = ui::Color::rgb(prefs_accent_color());

    for (size_t i = 0; i < n; ++i) {
      double frac = double(m_days[i].seconds) / double(maxSec);
      double bh = m_days[i].seconds > 0 ? std::max(3.0, frac * usableH) : 2.0;
      double bx = padX + i * slotW + (slotW - barW) * 0.5;
      double by = padTop + usableH - bh;
      ui::Color c = m_days[i].seconds > 0 ? accent : th.alternateBackground;
      p.fillRoundedRect({bx, by, barW, bh}, std::min(3.0, barW * 0.5), c);
    }
  }

 private:
  std::vector<er::Store::ReadingDay> m_days;
};

class HeatmapView : public ui::View {
 public:
  explicit HeatmapView(const std::vector<er::Store::ReadingHour>& hours) {
    for (auto& row : m_grid) row.fill(0);
    for (const auto& h : hours) {
      if (h.weekday >= 0 && h.weekday < 7 && h.hour >= 0 && h.hour < 24) {
        m_grid[h.weekday][h.hour] += h.seconds;
        m_max = std::max(m_max, m_grid[h.weekday][h.hour]);
      }
    }
  }

  ui::SizeF sizeHint() const override { return {460, 118}; }

 protected:
  void paint(ui::Painter& p) override {
    const auto& th = ui::Theme::current();
    ui::RectF r = localRect();
    p.fillRoundedRect(r, 10, th.secondBackground);

    double padX = 12;
    double padY = 12;
    double gap = 2;
    double cellW = std::max(2.0, (r.width - 2 * padX - 23 * gap) / 24.0);
    double cellH = std::max(2.0, (r.height - 2 * padY - 6 * gap) / 7.0);
    uint32_t accRgb = prefs_accent_color();

    for (int d = 0; d < 7; ++d) {
      for (int h = 0; h < 24; ++h) {
        double x = padX + h * (cellW + gap);
        double y = padY + d * (cellH + gap);
        int64_t val = m_grid[d][h];
        if (val <= 0 || m_max <= 0) {
          p.fillRoundedRect({x, y, cellW, cellH}, 2, th.alternateBackground);
        } else {
          double t = std::clamp(double(val) / double(m_max), 0.18, 1.0);
          uint8_t a = uint8_t(std::lround(t * 255.0));
          ui::Color c = ui::Color::fromArgb((uint32_t(a) << 24) | (accRgb & 0xFFFFFFu));
          p.fillRoundedRect({x, y, cellW, cellH}, 2, c);
        }
      }
    }
  }

 private:
  std::array<std::array<int64_t, 24>, 7> m_grid{};
  int64_t m_max = 0;
};

class StatsPanel : public ui::View {
 public:
  explicit StatsPanel(er::Store* store) {
    int64_t now = int64_t(std::time(nullptr));
    int64_t from30 = now - 30LL * 86400;

    auto summary = store->sessionSummary(0, now + 86400);
    int64_t finished = store->finishedCount(0, now + 86400);
    int64_t avg = summary.count > 0 ? summary.seconds / summary.count : 0;

    m_cards.push_back(addChild<StatCard>("Total time", formatDuration(summary.seconds)));
    m_cards.push_back(addChild<StatCard>("Finished", std::to_string(finished)));
    m_cards.push_back(addChild<StatCard>("Pages", std::to_string(summary.pages)));
    m_cards.push_back(addChild<StatCard>("Avg session", formatDuration(avg)));

    m_dailyTitle = addChild<ui::Label>("Last 30 days");
    m_dailyTitle->setWeight(600);
    m_dailyTitle->setFontSize(13);

    auto rawDays = store->readingDays(from30, now + 86400);
    std::map<std::string, er::Store::ReadingDay> byDay;
    for (const auto& d : rawDays) byDay[d.day] = d;
    std::vector<er::Store::ReadingDay> filled;
    for (int i = 29; i >= 0; --i) {
      std::string key = er::localDayString(now - int64_t(i) * 86400);
      auto it = byDay.find(key);
      if (it != byDay.end()) filled.push_back(it->second);
      else filled.push_back({key, 0, 0});
    }
    m_daily = addChild<DailyChartView>(std::move(filled));

    m_heatTitle = addChild<ui::Label>("Reading by weekday and hour");
    m_heatTitle->setWeight(600);
    m_heatTitle->setFontSize(13);
    m_heat = addChild<HeatmapView>(store->readingByHour(0, now + 86400));
  }

  ui::SizeF sizeHint() const override { return {500, 386}; }

 protected:
  void layout() override {
    double w = geometry().width;
    double gap = 10;
    double cw = (w - 3 * gap) / 4.0;
    for (size_t i = 0; i < m_cards.size(); ++i) {
      m_cards[i]->setGeometry({i * (cw + gap), 0, cw, 68});
    }
    double y = 84;
    m_dailyTitle->setGeometry({0, y, w, 20});
    y += 24;
    m_daily->setGeometry({0, y, w, 128});
    y += 142;
    m_heatTitle->setGeometry({0, y, w, 20});
    y += 24;
    m_heat->setGeometry({0, y, w, 114});
  }

 private:
  std::vector<StatCard*> m_cards;
  ui::Label* m_dailyTitle = nullptr;
  DailyChartView* m_daily = nullptr;
  ui::Label* m_heatTitle = nullptr;
  HeatmapView* m_heat = nullptr;
};

struct StatsState {
  std::unique_ptr<ui::DialogWindow> dialog;
};

StatsState& state() {
  static StatsState s;
  return s;
}

}  // namespace

void statistics_show(ui::Window* parent, er::Store* store) {
  auto dlg = std::make_unique<ui::DialogWindow>(parent, "Reading statistics", 540);
  dlg->setContent<StatsPanel>(store);
  dlg->onClosed = [] { state().dialog.reset(); };
  state().dialog = std::move(dlg);
  state().dialog->show();
}
