Name:           pagewren
Version:        0.9.6.2
Release:        1%{?dist}
Summary:        Lightweight e-book reader (EPUB, MOBI, AZW3) for Linux

License:        GPL-3.0-or-later
URL:            https://github.com/wyn-cmd/Pagewren
Source0:        %{url}/releases/download/v%{version}/%{name}-%{version}.tar.gz
# The WordNet database, converted at build time into the StarDict dictionary of pagewren-wordnet.
# Not part of Source0: fetch it with `spectool -g` or curl (the sha256 is checked in %prep).
Source1:        https://wordnetcode.princeton.edu/3.0/WordNet-3.0.tar.gz

BuildRequires:  gcc-c++
BuildRequires:  cmake >= 3.20
BuildRequires:  ninja-build
BuildRequires:  python3
BuildRequires:  pkgconfig(gtk4)
BuildRequires:  pkgconfig(libadwaita-1)
BuildRequires:  pkgconfig(sqlite3)
BuildRequires:  pkgconfig(freetype2)
BuildRequires:  pkgconfig(fribidi)
BuildRequires:  pkgconfig(harfbuzz) >= 8.0
BuildRequires:  pkgconfig(fontconfig)
BuildRequires:  pkgconfig(zlib)
BuildRequires:  pkgconfig(libpng)
BuildRequires:  pkgconfig(libjpeg)
BuildRequires:  pkgconfig(libunibreak) >= 6.0
BuildRequires:  pkgconfig(libwebp)
BuildRequires:  pkgconfig(libutf8proc)
BuildRequires:  pkgconfig(libxxhash)
BuildRequires:  desktop-file-utils
BuildRequires:  appstream

Requires:       hicolor-icon-theme

%description
Pagewren is a lightweight, efficient e-book reader for Linux, built with
GTK4 and libadwaita. It offers a cover-grid library with reading progress, a
paginated reading pane with adjustable text, light/dark/sepia themes, animated
page turns, bookmarks and a table of contents. The crengine rendering engine is
vendored and linked statically, so the package has no crengine dependency.

%package wordnet
Summary:        WordNet dictionary for Pagewren's Define action
License:        WordNet
BuildArch:      noarch
Requires:       %{name} = %{version}-%{release}

%description wordnet
WordNet 3.0, the English lexical database from Princeton University, converted to
a StarDict dictionary that Pagewren reads when you select a word and choose
Define. About 147,000 entries, including irregular forms such as "mice" and "went".
Other StarDict dictionaries can be added in ~/.local/share/pagewren/dictionaries.

%prep
%autosetup
echo "640db279c949a88f61f851dd54ebbb22d003f8b90b85267042ef85a3781d3a52  %{SOURCE1}" | sha256sum -c -
mkdir wordnet-src
tar -xzf %{SOURCE1} -C wordnet-src

%build
%cmake -G Ninja -DCMAKE_BUILD_TYPE=Release -DPAGEWREN_WORDNET_DIR=%{_builddir}/%{name}-%{version}/wordnet-src/WordNet-3.0/dict
%cmake_build

%install
%cmake_install

%check
ctest --test-dir %{_vpath_builddir} --output-on-failure
desktop-file-validate %{buildroot}%{_datadir}/applications/io.github.wyn-cmd.Pagewren.desktop
if command -v appstreamcli >/dev/null; then
  # AppStream treats warnings (the hyphen in the project's app id) as a failed
  # run; only errors should fail the package build.
  if ! out=$(appstreamcli validate --no-net %{buildroot}%{_metainfodir}/io.github.wyn-cmd.Pagewren.metainfo.xml 2>&1); then
    printf '%s\n' "$out"
    if printf '%s\n' "$out" | grep -q '^E:'; then
      exit 1
    fi
  fi
fi

%files
%license LICENSE
%{_bindir}/pagewren
%{_datadir}/applications/io.github.wyn-cmd.Pagewren.desktop
%{_metainfodir}/io.github.wyn-cmd.Pagewren.metainfo.xml
%{_datadir}/icons/hicolor/scalable/apps/io.github.wyn-cmd.Pagewren.svg
%{_datadir}/icons/hicolor/128x128/apps/io.github.wyn-cmd.Pagewren.png
%{_datadir}/icons/hicolor/256x256/apps/io.github.wyn-cmd.Pagewren.png
%{_datadir}/pagewren/epub.css
%{_datadir}/pagewren/hyph/

%files wordnet
%license data/wordnet/LICENSE
%dir %{_datadir}/pagewren/dictionaries
%{_datadir}/pagewren/dictionaries/wordnet/

%changelog
* Mon Dec 28 2026 Pagewren contributors <wyn-cmd@users.noreply.github.com> - 0.9.6.2-1
- 0.9.6.2 adds edition detection for GTK4 and Cuttlefish installs so the updater matches only the installed edition's packages and never mixes them up, and updates documentation and GitHub Pages for dynamic release downloads

* Mon Dec 28 2026 Pagewren contributors <wyn-cmd@users.noreply.github.com> - 0.9.6-1
- 0.9.6 separates the project into GTK4 and Cuttlefish editions sharing the same core and rendering engine, adds a native Cutefish UI frontend with full library and reader features, renders comics and image-only books borderless with aspect-preserving best-fit scaling and adaptive gradient backgrounds, fixes CBZ covers and filename titles, and adds Ctrl+O to open or import books

* Mon Dec 28 2026 Pagewren contributors <wyn-cmd@users.noreply.github.com> - 0.9.5-1
- 0.9.5 makes importing books faster by reading only the package file and cover for EPUBs, frees unused memory after every whole-book layout, and updates the app icon to an open book with a turning page on a brown tile

* Fri Dec 25 2026 Pagewren contributors <wyn-cmd@users.noreply.github.com> - 0.9.4-1
- 0.9.4 lowers memory use by drawing pages straight into the page image, fixes a crash when two threads used the layout engine at once, limits open books to 12 so the engine cannot run out of document slots, and recognizes comic archives by their contents so library copies open correctly

* Fri Dec 25 2026 Pagewren contributors <wyn-cmd@users.noreply.github.com> - 0.9.3-1
- 0.9.3 adds CBZ support, fixes two-page spreads for image-based EPUBs, enables smooth image scaling, remembers the last reader window size, widens the default two-page window, and adds fractional scaling support

* Sun Dec 20 2026 Pagewren contributors <wyn-cmd@users.noreply.github.com> - 0.9.2-1
- 0.9.2 improves battery life by caching rendered pages, reusing draw buffers and font lookups, batching database writes, and stopping the hidden loading spinner, and trims unused helpers and duplication

* Fri Dec 11 2026 Pagewren contributors <wyn-cmd@users.noreply.github.com> - 0.9.1-1
- 0.9.1 fixes reopening the statistics dialog, locale-dependent decimal parsing, Escape in fullscreen, and engine/store edge cases

* Thu Dec 10 2026 Pagewren contributors <wyn-cmd@users.noreply.github.com> - 0.9.0-1
- 0.9.0 adds link and footnote navigation, Markdown export for highlights and notes, series metadata and editable details, and fullscreen reading

* Sat Dec 05 2026 Pagewren contributors <wyn-cmd@users.noreply.github.com> - 0.8.1-1
- Release 0.8.1: reading statistics, and per-book theme and text size

* Sat Dec 05 2026 Pagewren contributors <wyn-cmd@users.noreply.github.com> - 0.8.0-1
- Release 0.8.0: hyphenation with the book's language dictionary, and a continue-reading row in the library

* Sat Dec 05 2026 Pagewren contributors <wyn-cmd@users.noreply.github.com> - 0.7.3-1
- Release 0.7.3: library status filter and sort order, and jump to page

* Sat Dec 05 2026 Pagewren contributors <wyn-cmd@users.noreply.github.com> - 0.7.2-1
- Release 0.7.2: find in book, edit highlight ranges and search the library

* Fri Dec 04 2026 Pagewren contributors <wyn-cmd@users.noreply.github.com> - 0.7.1-1
- Release 0.7.1: book flip in spreads and a coral accent colour

* Fri Dec 04 2026 Pagewren contributors <wyn-cmd@users.noreply.github.com> - 0.7.0-1
- Release 0.7.0: two-page spreads by default, spread-wide images, SVG images and self-update

* Thu Dec 03 2026 Pagewren contributors <wyn-cmd@users.noreply.github.com> - 0.6.2-1
- Release 0.6.2: AppImage builds and stylesheet lookup from relocated installs

* Thu Dec 03 2026 Pagewren contributors <wyn-cmd@users.noreply.github.com> - 0.6.1-1
- Release 0.6.1: DRM-free MOBI and AZW3 (Kindle KF8) support

* Wed Dec 02 2026 Pagewren contributors <wyn-cmd@users.noreply.github.com> - 0.6.0-1
- Release 0.6.0: two-page spread, highlights and notes, StarDict lookup and WordNet

* Wed Dec 02 2026 Pagewren contributors <wyn-cmd@users.noreply.github.com> - 0.5.0-1
- Release 0.5.0: library, reader, themes, page-turn animation, bookmarks
  and packaging

* Wed Dec 02 2026 Pagewren contributors <wyn-cmd@users.noreply.github.com> - 0.1.0-1
- Initial package: library, reader, themes, page-turn animation and bookmarks
