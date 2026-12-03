// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Kindle KF8 (AZW3) support. crengine only reads the legacy MOBI 6 part of a Kindle file, so a KF8-only
// book (the usual AZW3) is converted to an EPUB first: the skeleton/chunk text is reassembled into
// XHTML files, kindle: links are rewritten, and the metadata, images, CSS and table of contents are
// packed into a plain EPUB that the normal EPUB code opens. No GTK, no crengine.
#include <string>

namespace er {

// Converts a DRM-free KF8-only book (the usual AZW3) to an EPUB at dstEpub. False with a reason in *error
// for anything else (not a Kindle file, a MOBI 6 or hybrid book, DRM, an unsupported variant).
bool kf8ToEpub(const std::string& srcPath, const std::string& dstEpub, std::string* error = nullptr);

// The path to hand to the EPUB/MOBI engine: srcPath itself unless it is a KF8-only book, in which case an
// EPUB converted from it, cached under $XDG_CACHE_HOME/pagewren/kf8. Falls back to srcPath (with a
// message on stderr) if conversion fails. MOBI 6 and hybrid files are returned unchanged for crengine.
std::string kf8Resolve(const std::string& srcPath);

}  // namespace er
