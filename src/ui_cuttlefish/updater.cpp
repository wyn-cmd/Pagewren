// SPDX-License-Identifier: GPL-3.0-or-later
#include "updater.h"

#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <memory>
#include <string>
#include <thread>

#include "base/event_loop.h"
#include "prefs.h"
#include "store.h"
#include "ui/dialog_window.h"
#include "ui/toast.h"
#include "ui/window.h"
#include "update.h"
#include "version.h"

namespace ui = cutefish::ui;

namespace {

std::string fetchUrl(const std::string& url) {
  std::string cmd = "curl -fsSL --max-time 10 -H 'Accept: application/vnd.github+json' '" + url + "' 2>/dev/null";
  FILE* fp = popen(cmd.c_str(), "r");
  if (!fp) return {};
  std::string out;
  char buf[4096];
  while (size_t n = std::fread(buf, 1, sizeof buf, fp)) out.append(buf, n);
  int rc = pclose(fp);
  return rc == 0 ? out : std::string();
}

void openUrl(const std::string& url) {
  std::string cmd = "xdg-open '" + url + "' >/dev/null 2>&1 &";
  (void)std::system(cmd.c_str());
}

void runCheck(ui::Window* parent, er::Store* store, bool manual) {
  if (!parent || !store) return;
  auto loop = cutefish::base::EventLoop::current() ? cutefish::base::EventLoop::current()->handle()
                                                   : cutefish::base::LoopHandle{};
  store->setIntSetting("update_last_check", int(std::time(nullptr)));

  std::thread([parent, manual, loop] {
    std::string body = fetchUrl(er::update::kLatestReleaseApi);
    er::update::Release rel;
    auto parsed = body.empty() ? er::update::Parse::Bad : er::update::parseRelease(body, er::version(), rel);
    auto finish = [parent, manual, parsed, rel] {
      if (parsed == er::update::Parse::Newer) {
        er::update::Host host;
        host.edition = er::update::Edition::Cuttlefish;
        static std::unique_ptr<ui::ConfirmDialog> dlg;
        dlg = std::make_unique<ui::ConfirmDialog>(
            parent, "Update available",
            "Pagewren (" + std::string(er::update::editionName(host.edition)) + ") " + rel.version +
                " is available. Open the release page to download it?");
        dlg->setConfirmText("Open release");
        dlg->setCancelText("Later");
        dlg->onAccepted = [url = rel.url] {
          openUrl(url);
          dlg.reset();
        };
        dlg->onRejected = [] { dlg.reset(); };
        dlg->show();
      } else if (manual) {
        static std::unique_ptr<ui::ConfirmDialog> info;
        std::string msg = parsed == er::update::Parse::UpToDate
                              ? "You are running the latest " +
                                    std::string(er::update::editionName(er::update::Edition::Cuttlefish)) +
                                    " version (" + std::string(er::version()) + ")."
                              : "Could not check for updates right now.";
        info = std::make_unique<ui::ConfirmDialog>(parent, "Updates", msg);
        info->setConfirmText("OK");
        info->setCancelVisible(false);
        info->onAccepted = [] { info.reset(); };
        info->show();
      }
    };
    loop.post(std::move(finish));
  }).detach();
}

}  // namespace

void updater_start(ui::Window* parent, er::Store* store) {
  if (!prefs().updateCheck || !store) return;
  auto last = store->intSetting("update_last_check").value_or(0);
  int now = int(std::time(nullptr));
  if (now - last < 86400) return;
  runCheck(parent, store, false);
}

void updater_check_now(ui::Window* parent, er::Store* store) {
  runCheck(parent, store, true);
}
