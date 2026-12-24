// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Comic book archive (.cbz) support. A CBZ is a ZIP archive of image files; this converts it into a
// minimal EPUB (one XHTML page per image in natural filename order, first image as cover) that the
// regular EPUB engine renders. No GTK, no crengine.
#include <string>

namespace er {

// Converts a .cbz archive to an EPUB at dstEpub. False with a reason in *error on failure.
bool cbzToEpub(const std::string& srcPath, const std::string& dstEpub, std::string* error = nullptr);

// The path to hand to the engine: srcPath itself unless it is a .cbz file, in which case a cached EPUB
// converted from it under $XDG_CACHE_HOME/pagewren/cbz. Falls back to srcPath (with a message on stderr)
// if conversion fails.
std::string cbzResolve(const std::string& srcPath);

}  // namespace er
