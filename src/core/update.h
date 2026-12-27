// SPDX-License-Identifier: GPL-3.0-or-later
// Self-update logic with no GTK: reading a GitHub release, comparing versions, choosing what to install
// for the machine at hand, and checking a download against its checksum. The UI (src/ui/updater.cpp) does
// the network and the installing.
#pragma once
#include <string>
#include <vector>

namespace er {
namespace update {

// Files are only ever fetched from this repository's releases.
extern const char* const kLatestReleaseApi;
extern const char* const kReleasePagePrefix;
extern const char* const kDownloadPrefix;

struct Asset {
  std::string name, url;
};

struct Release {
  std::string version;  // without the tag's "v", for example "0.7.0"
  std::string url;      // the release page
  std::vector<Asset> assets;
  const Asset* find(const std::string& name) const;
};

// Whether candidate is newer than current. Dotted numbers, a missing part counts as zero, a suffix after
// "-" or "+" is ignored. Anything that is not a version is never newer.
bool isNewer(const std::string& current, const std::string& candidate);

enum class Parse { Newer, UpToDate, Bad };
// Reads the releases API's JSON. Drafts and pre-releases count as up to date; a release page outside this
// repository is Bad. Assets with an odd name or an address outside this repository are dropped.
Parse parseRelease(const std::string& json, const std::string& current, Release& out);

enum class Tool { Apt, Dnf, Zypper, Rpm };
enum class Edition { Gtk4, Cuttlefish };

const char* editionName(Edition edition);
// Determines the installed edition from the executable path (pagewren-cuttlefish is Cuttlefish, otherwise GTK4).
Edition detectEdition(const std::string& exe);

struct Host {
  std::string arch = "x86_64";
  std::string exe;       // the running program
  std::string appimage;  // $APPIMAGE, when started from one
  std::vector<std::string> tools;  // package tools on PATH: dpkg, dnf, zypper, rpm
  bool pkexec = false;   // polkit's password prompt is available
  Edition edition = Edition::Gtk4;
  bool has(const std::string& tool) const;
};

struct Plan {
  enum Kind {
    Page,         // nothing automatic applies: open the release page
    AppImage,     // replace the AppImage file
    PackageAuto,  // download a package and install it through pkexec
    Package       // download a package and show the install command
  } kind = Page;
  Asset package;        // the file to download (the AppImage, .deb or .rpm)
  Asset checksum;       // its <name>.sha256 file
  Tool tool = Tool::Apt;
  std::string target;   // AppImage: the file to replace
};

// Decides what can be done for release on host. Every automatic route needs the release to carry the
// package and its .sha256 file.
Plan plan(const Host& host, const Release& release);

// The terminal command that installs file, with the path quoted for the shell.
std::string installCommand(Tool tool, const std::string& file);

// The expected SHA-256 for name from a sha256sum-style text ("<hash>  <name>"), lower case, or "".
std::string expectedHash(const std::string& sums, const std::string& name);

// Lower-case hex SHA-256 of a file; "" if it cannot be read.
std::string fileSha256(const std::string& path);
std::string sha256(const std::string& data);

}  // namespace update
}  // namespace er
