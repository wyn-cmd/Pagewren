// SPDX-License-Identifier: GPL-3.0-or-later
// Checking GitHub for a newer release, downloading it into the cache and installing it.
//
// What happens depends on how Pagewren was installed (see er::update::plan):
//  - AppImage: the new AppImage replaces the file Pagewren started from.
//  - .deb or .rpm under /usr: installed through pkexec, so polkit puts up the administrator password dialog.
//    Without pkexec the package is downloaded and its install command is shown.
//  - anything else: the release page opens in the browser.
// Every download is checked against the release's <file>.sha256 before it is used. That file comes from the
// same release, so it catches a damaged download, not a release that was itself tampered with; nothing is
// signed. The network is the system curl, restricted to https.
#include "updater.h"

#include <glib/gstdio.h>
#include <gio/gio.h>

#include <sys/stat.h>
#include <unistd.h>

#include <ctime>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

#include "prefs.h"
#include "store.h"
#include "update.h"
#include "version.h"

namespace {

namespace up = er::update;
namespace fs = std::filesystem;

constexpr int kCheckIntervalHours = 24;

struct State {
  AdwBanner* banner = nullptr;
  GtkWindow* window = nullptr;
  er::Store* store = nullptr;
  up::Release release;
  up::Plan plan;
  up::Host host;
  std::string restartExe;
  enum Stage { Idle, Available, Working, Ready } stage = Idle;
  bool checking = false;
  std::vector<std::function<void(const std::string&)>> checkWaiters;
};
State g;

// ---- running curl ----
// Returns true on exit status 0. out gets stdout (text) when asked for; err the last line of stderr.
bool runProgram(const std::vector<std::string>& args, std::string* out, std::string* err, const std::vector<std::string>& env = {}) {
  std::vector<const char*> argv;
  for (auto& a : args) argv.push_back(a.c_str());
  argv.push_back(nullptr);
  GError* e = nullptr;
  GSubprocessLauncher* l = g_subprocess_launcher_new(static_cast<GSubprocessFlags>(G_SUBPROCESS_FLAGS_STDOUT_PIPE | G_SUBPROCESS_FLAGS_STDERR_PIPE));
  for (size_t i = 0; i + 1 < env.size(); i += 2) g_subprocess_launcher_setenv(l, env[i].c_str(), env[i + 1].c_str(), TRUE);
  GSubprocess* p = g_subprocess_launcher_spawnv(l, argv.data(), &e);
  g_object_unref(l);
  if (!p) {
    if (err) *err = e ? e->message : "could not run " + args[0];
    g_clear_error(&e);
    return false;
  }
  char *so = nullptr, *se = nullptr;
  bool ok = g_subprocess_communicate_utf8(p, nullptr, nullptr, &so, &se, &e) && g_subprocess_get_if_exited(p) &&
            g_subprocess_get_exit_status(p) == 0;
  if (out && so) *out = so;
  if (err) {
    std::string t = se ? se : "";
    while (!t.empty() && (t.back() == '\n' || t.back() == ' ')) t.pop_back();
    size_t nl = t.rfind('\n');
    *err = nl == std::string::npos ? t : t.substr(nl + 1);
    if (err->empty() && e) *err = e->message;
    if (err->empty() && !ok) *err = "no reason was given";
    if (err->size() > 400) err->resize(400);
  }
  g_free(so);
  g_free(se);
  g_clear_error(&e);
  g_object_unref(p);
  return ok;
}

std::vector<std::string> curl(std::vector<std::string> extra, const std::string& url) {
  std::vector<std::string> a = {"curl", "-fsSL", "--proto", "=https", "--proto-redir", "=https", "--connect-timeout", "15",
                                "-A", std::string("Pagewren/") + er::version()};
  a.insert(a.end(), extra.begin(), extra.end());
  a.push_back(url);
  return a;
}

up::Host detectHost() {
  up::Host h;
  std::error_code ec;
  h.exe = fs::read_symlink("/proc/self/exe", ec).string();
  h.edition = up::detectEdition(h.exe);
  if (const char* ai = std::getenv("APPIMAGE")) h.appimage = ai;
  for (const char* t : {"dpkg", "dnf", "zypper", "rpm"}) {
    gchar* path = g_find_program_in_path(t);
    if (path) h.tools.push_back(t);
    g_free(path);
  }
  gchar* pk = g_find_program_in_path("pkexec");
  h.pkexec = pk != nullptr;
  g_free(pk);
  return h;
}

int hoursNow() { return static_cast<int>(std::time(nullptr) / 3600); }

// ---- banner ----
void showBanner(const std::string& title, const char* button) {
  if (!g.banner) return;
  adw_banner_set_title(g.banner, title.c_str());
  adw_banner_set_button_label(g.banner, button);
  adw_banner_set_revealed(g.banner, TRUE);
}

void hideBanner() {
  if (g.banner) adw_banner_set_revealed(g.banner, FALSE);
}

// ---- check ----
struct CheckJob {
  std::string out, err;
  bool ok = false;
  std::function<void(const std::string&)> done;  // a one-line status, run on the main thread
};

void checkWorker(GTask* task, gpointer, gpointer data, GCancellable*) {
  auto* j = static_cast<CheckJob*>(data);
  j->ok = runProgram(curl({"--max-time", "10", "-H", "Accept: application/vnd.github+json"}, up::kLatestReleaseApi), &j->out, &j->err);
  g_task_return_boolean(task, TRUE);
}

void checkDone(GObject*, GAsyncResult* res, gpointer) {
  auto* j = static_cast<CheckJob*>(g_task_get_task_data(G_TASK(res)));
  g.checking = false;
  std::string status;
  if (!j->ok) {
    status = "Could not reach GitHub: " + (j->err.empty() ? std::string("no answer") : j->err);
  } else {
    if (g.store) g.store->setIntSetting("update_checked", hoursNow());
    up::Release r;
    switch (up::parseRelease(j->out, er::version(), r)) {
      case up::Parse::Newer:
        g.release = r;
        g.plan = up::plan(g.host, r);
        g.stage = State::Available;
        showBanner("Pagewren " + r.version + " is available", g.plan.kind == up::Plan::Page ? "View Release" : "Update");
        status = "Pagewren " + r.version + " is available";
        break;
      case up::Parse::UpToDate: status = std::string("Pagewren is up to date (") + er::version() + ")"; break;
      default: status = "The release information was not understood"; break;
    }
  }
  if (j->done) j->done(status);
  auto waiters = std::move(g.checkWaiters);
  g.checkWaiters.clear();
  for (auto& w : waiters) if (w) w(status);
}

void startCheck(std::function<void(const std::string&)> done) {
  if (g.checking) return;
  g.checking = true;
  auto* j = new CheckJob;
  j->done = std::move(done);
  GTask* t = g_task_new(nullptr, nullptr, checkDone, nullptr);
  g_task_set_task_data(t, j, [](gpointer p) { delete static_cast<CheckJob*>(p); });
  g_task_run_in_thread(t, checkWorker);
  g_object_unref(t);
}

// ---- install ----
struct ApplyJob {
  up::Plan plan;
  std::string exe;
  std::string error, command, file, restartExe;
};

std::string cacheDir() { return std::string(g_get_user_cache_dir()) + "/pagewren/updates"; }

// Downloads asset into the cache as its own name and checks it against its checksum file. The file only
// gets its final name once it has passed.
bool downloadVerified(const up::Plan& plan, std::string& path, std::string& error) {
  std::string sums, err;
  if (!runProgram(curl({"--max-time", "30", "--max-filesize", "65536"}, plan.checksum.url), &sums, &err)) {
    error = "could not fetch the checksum: " + err;
    return false;
  }
  std::string expected = up::expectedHash(sums, plan.package.name);
  if (expected.empty()) {
    error = plan.package.name + " is not in its checksum file";
    return false;
  }
  std::error_code ec;
  fs::remove_all(cacheDir(), ec);  // nothing from an earlier attempt is reused
  fs::create_directories(cacheDir(), ec);
  if (ec) {
    error = cacheDir() + ": " + ec.message();
    return false;
  }
  path = cacheDir() + "/" + plan.package.name;
  std::string part = path + ".part";
  if (!runProgram(curl({"--speed-limit", "1000", "--speed-time", "30", "-o", part}, plan.package.url), nullptr, &err)) {
    fs::remove(part, ec);
    error = "the download failed: " + err;
    return false;
  }
  if (up::fileSha256(part) != expected) {
    fs::remove(part, ec);
    error = plan.package.name + " did not match its checksum";
    return false;
  }
  fs::rename(part, path, ec);
  if (ec) {
    error = path + ": " + ec.message();
    return false;
  }
  return true;
}

bool installPackage(up::Tool tool, const std::string& file, std::string& error) {
  std::vector<std::string> a = {"pkexec"};
  std::vector<std::string> env;
  switch (tool) {
    case up::Tool::Apt:
      a.insert(a.end(), {"apt-get", "install", "-y", file});
      env = {"DEBIAN_FRONTEND", "noninteractive"};  // nothing to ask about
      break;
    case up::Tool::Dnf: a.insert(a.end(), {"dnf", "install", "-y", file}); break;
    case up::Tool::Zypper: a.insert(a.end(), {"zypper", "--non-interactive", "install", "--allow-unsigned-rpm", file}); break;
    default: a.insert(a.end(), {"rpm", "-U", "--replacepkgs", file}); break;
  }
  std::string err;
  if (runProgram(a, nullptr, &err, env)) return true;
  error = "the package could not be installed: " + err;
  return false;
}

// Puts the new AppImage beside the old one and renames it over it. A rename over a running file is safe on
// Unix: the running copy keeps the old file until it exits.
bool replaceAppImage(const std::string& from, const std::string& target, std::string& error) {
  std::error_code ec;
  std::string tmp = target + ".update";
  fs::copy_file(from, tmp, fs::copy_options::overwrite_existing, ec);
  if (!ec && ::chmod(tmp.c_str(), 0755) != 0) ec = std::error_code(errno, std::generic_category());
  if (!ec) fs::rename(tmp, target, ec);
  if (ec) {
    std::error_code ignore;
    fs::remove(tmp, ignore);
    error = "could not replace " + target + ": " + ec.message();
    return false;
  }
  return true;
}

void applyWorker(GTask* task, gpointer, gpointer data, GCancellable*) {
  auto* j = static_cast<ApplyJob*>(data);
  std::string file;
  if (downloadVerified(j->plan, file, j->error)) {
    std::error_code ec;
    switch (j->plan.kind) {
      case up::Plan::AppImage:
        if (replaceAppImage(file, j->plan.target, j->error)) j->restartExe = j->plan.target;
        fs::remove_all(cacheDir(), ec);
        break;
      case up::Plan::PackageAuto:
        if (installPackage(j->plan.tool, file, j->error)) j->restartExe = j->exe;
        fs::remove_all(cacheDir(), ec);  // the package manager keeps its own copy
        break;
      default:  // Package: leave the file for the user to install
        j->file = file;
        j->command = up::installCommand(j->plan.tool, file);
        break;
    }
  }
  g_task_return_boolean(task, TRUE);
}

void showCommand(const std::string& file, const std::string& command) {
  static std::string cmd;
  cmd = command;
  AdwDialog* d = adw_alert_dialog_new("Update downloaded", nullptr);
  std::string body = "Pagewren could not ask for administrator rights, so it did not install the update. It is saved in " + file +
                     ". Install it with:\n\n" + command;
  adw_alert_dialog_set_body(ADW_ALERT_DIALOG(d), body.c_str());
  adw_alert_dialog_add_responses(ADW_ALERT_DIALOG(d), "close", "Close", "copy", "Copy Command", nullptr);
  adw_alert_dialog_set_default_response(ADW_ALERT_DIALOG(d), "copy");
  g_signal_connect(d, "response", G_CALLBACK(+[](AdwAlertDialog*, const char* r, gpointer) {
    if (g_strcmp0(r, "copy") == 0 && g.window)
      gdk_clipboard_set_text(gtk_widget_get_clipboard(GTK_WIDGET(g.window)), cmd.c_str());
  }), nullptr);
  adw_dialog_present(d, g.window ? GTK_WIDGET(g.window) : nullptr);
}

void applyDone(GObject*, GAsyncResult* res, gpointer) {
  auto* j = static_cast<ApplyJob*>(g_task_get_task_data(G_TASK(res)));
  if (!j->error.empty()) {
    g.stage = State::Available;
    showBanner("Update failed: " + j->error, "Try Again");
  } else if (!j->restartExe.empty()) {
    g.stage = State::Ready;
    g.restartExe = j->restartExe;
    showBanner("Pagewren " + g.release.version + " is installed. Restart to use it.", "Restart");
  } else {
    g.stage = State::Available;
    hideBanner();
    showCommand(j->file, j->command);
  }
}

void startApply() {
  g.stage = State::Working;
  showBanner("Downloading Pagewren " + g.release.version + "…", nullptr);
  auto* j = new ApplyJob;
  j->plan = g.plan;
  j->exe = g.host.exe;
  GTask* t = g_task_new(nullptr, nullptr, applyDone, nullptr);
  g_task_set_task_data(t, j, [](gpointer p) { delete static_cast<ApplyJob*>(p); });
  g_task_run_in_thread(t, applyWorker);
  g_object_unref(t);
}

// Starts the new version once this process has gone, then quits. A single-instance app would otherwise hand
// the new launch to the old process.
void restart() {
  const char* script = "while kill -0 \"$1\" 2>/dev/null; do sleep 0.2; done; exec \"$2\"";
  std::string pid = std::to_string(getpid());
  const char* argv[] = {"sh", "-c", script, "pagewren-update", pid.c_str(), g.restartExe.c_str(), nullptr};
  gchar** env = g_get_environ();
  for (const char* v : {"APPIMAGE", "APPDIR", "ARGV0", "OWD"}) env = g_environ_unsetenv(env, v);
  GError* e = nullptr;
  bool ok = g_spawn_async(nullptr, const_cast<gchar**>(argv), env,
                          static_cast<GSpawnFlags>(G_SPAWN_SEARCH_PATH | G_SPAWN_STDOUT_TO_DEV_NULL | G_SPAWN_STDERR_TO_DEV_NULL),
                          nullptr, nullptr, nullptr, &e);
  g_strfreev(env);
  if (!ok) {
    showBanner(std::string("Could not restart: ") + (e ? e->message : "unknown error") + ". Start Pagewren again.", nullptr);
    g_clear_error(&e);
    return;
  }
  if (g.window) g_application_quit(G_APPLICATION(gtk_window_get_application(g.window)));
}

void bannerClicked(AdwBanner*, gpointer) {
  switch (g.stage) {
    case State::Available:
      if (g.plan.kind == up::Plan::Page) {
        // The address was checked against the release page prefix when the release was read.
        gtk_show_uri(g.window, g.release.url.c_str(), GDK_CURRENT_TIME);
      } else {
        startApply();
      }
      break;
    case State::Ready: restart(); break;
    default: break;
  }
}

}  // namespace

GtkWidget* updater_banner_new(GtkWindow* window, er::Store* store) {
  g.window = window;
  g.store = store;
  g.host = detectHost();
  GtkWidget* b = adw_banner_new("");
  g.banner = ADW_BANNER(b);
  adw_banner_set_revealed(g.banner, FALSE);
  g_signal_connect(b, "button-clicked", G_CALLBACK(bannerClicked), nullptr);
  g_signal_connect(b, "destroy", G_CALLBACK(+[](GtkWidget*, gpointer) { g.banner = nullptr; g.window = nullptr; }), nullptr);
  // A release already found keeps its banner when the library window is shown again.
  if (g.stage == State::Available) showBanner("Pagewren " + g.release.version + " is available", g.plan.kind == up::Plan::Page ? "View Release" : "Update");
  if (g.stage == State::Ready) showBanner("Pagewren " + g.release.version + " is installed. Restart to use it.", "Restart");
  int last = store ? store->intSetting("update_checked").value_or(0) : 0;
  if (prefs().updateCheck && g.stage == State::Idle && (last == 0 || hoursNow() - last >= kCheckIntervalHours)) startCheck(nullptr);
  return b;
}

void updater_check_now(er::Store* store, void (*done)(const char*, void*), void* user) {
  if (!g.store) g.store = store;
  if (g.host.exe.empty()) g.host = detectHost();
  if (g.checking) {
    if (done) g.checkWaiters.push_back([done, user](const std::string& s) { done(s.c_str(), user); });
    return;
  }
  startCheck([done, user](const std::string& s) { if (done) done(s.c_str(), user); });
}
