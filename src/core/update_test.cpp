// SPDX-License-Identifier: GPL-3.0-or-later
#include <cstdio>
#include <fstream>

#include "update.h"

using namespace er::update;

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)

static const char* kBase = "https://github.com/wyn-cmd/Pagewren/releases/";

static std::string releaseJson(const std::string& tag, const std::string& extra = "", const std::string& assets = "[]") {
  return "{\"draft\":false,\"prerelease\":false,\"tag_name\":\"" + tag + "\",\"html_url\":\"" + kBase + "tag/" + tag +
         "\",\"assets\":" + assets + extra + "}";
}
static std::string asset(const std::string& name, const std::string& host = "https://github.com/wyn-cmd/Pagewren/releases/download/v0.7.0/") {
  return "{\"name\":\"" + name + "\",\"browser_download_url\":\"" + host + name + "\"}";
}

static Release releaseWith(std::initializer_list<const char*> names) {
  Release r;
  r.version = "0.7.0";
  r.url = std::string(kBase) + "tag/v0.7.0";
  for (const char* n : names) r.assets.push_back({n, std::string(kDownloadPrefix) + "v0.7.0/" + n});
  return r;
}

int main() {
  CHECK(isNewer("0.6.2", "0.7.0"));
  CHECK(isNewer("0.6.2", "v0.7"));
  CHECK(isNewer("0.9.9", "1.0.0"));
  CHECK(isNewer("0.6.2", "0.6.2.1"));
  CHECK(isNewer("0.6.9", "0.6.10"));  // numbers, not text
  CHECK(!isNewer("0.7.0", "0.6.2"));
  CHECK(!isNewer("0.7.0", "0.7.0"));
  CHECK(!isNewer("0.7.0", "v0.7.0"));
  CHECK(!isNewer("0.7.0", "garbage"));
  CHECK(!isNewer("0.7.0", ""));
  CHECK(!isNewer("0.7.0", "0.7.0-beta"));

  Release r;
  CHECK(parseRelease(releaseJson("v0.7.0"), "0.6.2", r) == Parse::Newer);
  CHECK(r.version == "0.7.0" && r.url == std::string(kBase) + "tag/v0.7.0");
  CHECK(parseRelease(releaseJson("v0.7.0"), "0.7.0", r) == Parse::UpToDate);
  CHECK(parseRelease(releaseJson("v0.6.0"), "0.7.0", r) == Parse::UpToDate);
  {
    std::string j = releaseJson("v0.7.0");
    j.replace(j.find("\"draft\":false"), std::string("\"draft\":false").size(), "\"draft\":true");
    CHECK(parseRelease(j, "0.6.2", r) == Parse::UpToDate);
    j = releaseJson("v0.7.0");
    j.replace(j.find("\"prerelease\":false"), std::string("\"prerelease\":false").size(), "\"prerelease\":true");
    CHECK(parseRelease(j, "0.6.2", r) == Parse::UpToDate);
  }
  CHECK(parseRelease("not json", "0.6.2", r) == Parse::Bad);
  CHECK(parseRelease("{}", "0.6.2", r) == Parse::Bad);
  {
    std::string j = releaseJson("v0.7.0");
    j.replace(j.find(kBase), std::string(kBase).size(), "https://example.com/");
    CHECK(parseRelease(j, "0.6.2", r) == Parse::Bad);  // a release page outside the repository
  }
  {  // foreign and oddly named assets are dropped
    std::string assets = "[" + asset("Pagewren-0.7.0-x86_64.AppImage") + "," + asset("evil.rpm", "https://example.com/") + "," +
                         asset("../x.rpm") + "," + asset("C:evil") + "]";
    CHECK(parseRelease(releaseJson("v0.7.0", "", assets), "0.6.2", r) == Parse::Newer);
    CHECK(r.assets.size() == 1 && r.find("Pagewren-0.7.0-x86_64.AppImage"));
  }

  const char* appimage = "Pagewren-0.7.0-x86_64.AppImage";
  const char* rpm = "pagewren-0.7.0-1.fc45.x86_64.rpm";
  const char* deb = "pagewren_0.7.0-1_amd64.deb";
  Release all = releaseWith({appimage, "Pagewren-0.7.0-x86_64.AppImage.sha256", rpm, "pagewren-0.7.0-1.fc45.x86_64.rpm.sha256",
                             "pagewren-wordnet-0.7.0-1.fc45.noarch.rpm", deb, "pagewren_0.7.0-1_amd64.deb.sha256"});
  {
    Host h;
    h.exe = "/tmp/.mount_x/usr/bin/pagewren";
    h.appimage = "/home/a/Pagewren.AppImage";
    Plan p = plan(h, all);
    CHECK(p.kind == Plan::AppImage && p.package.name == appimage && p.target == h.appimage);
    CHECK(p.checksum.name == std::string(appimage) + ".sha256");
  }
  {
    Host h;
    h.exe = "/usr/bin/pagewren";
    h.tools = {"dpkg"};
    Plan p = plan(h, all);
    CHECK(p.kind == Plan::Package && p.tool == Tool::Apt && p.package.name == deb);
    h.pkexec = true;
    CHECK(plan(h, all).kind == Plan::PackageAuto);
    h.tools = {"rpm", "dnf"};
    p = plan(h, all);
    CHECK(p.kind == Plan::PackageAuto && p.tool == Tool::Dnf && p.package.name == rpm);  // not the wordnet rpm
  }
  {
    Host h;
    h.exe = "/usr/local/bin/pagewren";
    h.tools = {"dnf"};
    h.pkexec = true;
    CHECK(plan(h, all).kind == Plan::Page);  // /usr/local is not a package install
    h.exe = "/home/a/build/src/ui/pagewren";
    CHECK(plan(h, all).kind == Plan::Page);
    h.exe = "/usr/bin/pagewren";
    h.arch = "aarch64";
    CHECK(plan(h, all).kind == Plan::Page);
  }
  {  // no checksum file for the package: nothing automatic
    Release noSum = releaseWith({rpm});
    Host h;
    h.exe = "/usr/bin/pagewren";
    h.tools = {"dnf"};
    h.pkexec = true;
    CHECK(plan(h, noSum).kind == Plan::Page);
  }
  CHECK(installCommand(Tool::Dnf, "/tmp/it's.rpm") == "sudo dnf install '/tmp/it'\\''s.rpm'");
  CHECK(installCommand(Tool::Zypper, "/tmp/a.rpm") == "sudo zypper install '/tmp/a.rpm'");
  CHECK(installCommand(Tool::Rpm, "/tmp/a.rpm") == "sudo rpm -U '/tmp/a.rpm'");
  {
    Host h;
    h.exe = "/usr/bin/pagewren";
    h.tools = {"rpm", "zypper"};
    h.pkexec = true;
    Plan p = plan(h, all);
    CHECK(p.kind == Plan::PackageAuto && p.tool == Tool::Zypper && p.package.name == rpm);
    h.tools = {"rpm"};
    p = plan(h, all);
    CHECK(p.kind == Plan::PackageAuto && p.tool == Tool::Rpm && p.package.name == rpm);
  }
  {
    Release bad;
    CHECK(parseRelease(R"({"tag_name":"v99.0.0","assets":"nope"})", "0.9.0", bad) == Parse::Bad);
  }
  {
    CHECK(detectEdition("/usr/bin/pagewren") == Edition::Gtk4);
    CHECK(detectEdition("/usr/bin/pagewren-cuttlefish") == Edition::Cuttlefish);
    CHECK(std::string(editionName(Edition::Gtk4)) == "GTK4");
    CHECK(std::string(editionName(Edition::Cuttlefish)) == "Cuttlefish");

    const char* cfApp = "Pagewren-Cuttlefish-0.7.0-x86_64.AppImage";
    const char* cfRpm = "pagewren-cuttlefish-0.7.0-1.fc45.x86_64.rpm";
    const char* cfDeb = "pagewren-cuttlefish_0.7.0-1_amd64.deb";
    Release both = releaseWith({appimage, "Pagewren-0.7.0-x86_64.AppImage.sha256",
                                rpm, "pagewren-0.7.0-1.fc45.x86_64.rpm.sha256",
                                deb, "pagewren_0.7.0-1_amd64.deb.sha256",
                                cfApp, "Pagewren-Cuttlefish-0.7.0-x86_64.AppImage.sha256",
                                cfRpm, "pagewren-cuttlefish-0.7.0-1.fc45.x86_64.rpm.sha256",
                                cfDeb, "pagewren-cuttlefish_0.7.0-1_amd64.deb.sha256"});
    Host h;
    h.edition = Edition::Cuttlefish;
    h.exe = "/usr/bin/pagewren-cuttlefish";
    h.tools = {"dnf"};
    h.pkexec = true;
    Plan p = plan(h, both);
    CHECK(p.kind == Plan::PackageAuto && p.package.name == cfRpm);
    h.tools = {"dpkg"};
    p = plan(h, both);
    CHECK(p.kind == Plan::PackageAuto && p.package.name == cfDeb);
    h.appimage = "/home/a/Pagewren-Cuttlefish.AppImage";
    p = plan(h, both);
    CHECK(p.kind == Plan::AppImage && p.package.name == cfApp);
    // Cuttlefish must never fall back to installing the GTK4 package when no Cuttlefish asset exists.
    h.appimage.clear();
    h.tools = {"dnf"};
    CHECK(plan(h, all).kind == Plan::Page);
  }

  CHECK(sha256("") == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
  CHECK(sha256("abc") == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
  // SHA-256 block padding boundaries (55, 56, 64 bytes).
  CHECK(sha256(std::string(55, 'a')) == "9f4390f8d30c2dd92ec9f095b65e2b9ae9b0a925a5258e241c9f1e910f734318");
  CHECK(sha256(std::string(56, 'a')) == "b35439a4ac6f0948b6d6f9e3c6af0f5f590ce20f1bde7090ef7970686ec6738a");
  CHECK(sha256(std::string(64, 'a')) == "ffe054fe7ae0cb6dc65c3af9b61d5209f439851db43d0ba5997337df154668eb");
  CHECK(sha256(std::string(1000, 'a')) == "41edece42d63e8d9bf515a9ba6932e1c20cbc9f5a5d134645adb5db1b9737ea3");
  {
    std::string path = "update_test.tmp";
    std::ofstream(path, std::ios::binary) << "abc";
    CHECK(fileSha256(path) == sha256("abc"));
    std::remove(path.c_str());
    CHECK(fileSha256("no/such/file").empty());
  }
  std::string hash(64, 'a');
  CHECK(expectedHash(hash + "  a.rpm\n" + std::string(64, 'B') + " *b.rpm\n", "a.rpm") == hash);
  CHECK(expectedHash(hash + "  a.rpm\n" + std::string(64, 'B') + " *b.rpm\n", "b.rpm") == std::string(64, 'b'));
  CHECK(expectedHash(hash + "  a.rpm\r\n", "a.rpm") == hash);
  CHECK(expectedHash(hash + "  a.rpm\n", "c.rpm").empty());
  CHECK(expectedHash("tooshort  a.rpm\n", "a.rpm").empty());

  if (failures == 0) std::printf("update ok\n");
  return failures == 0 ? 0 : 1;
}
