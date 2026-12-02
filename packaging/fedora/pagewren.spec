Name:           pagewren
Version:        0.5.0
Release:        1%{?dist}
Summary:        Lightweight EPUB reader for Linux

License:        GPL-3.0-or-later
URL:            https://github.com/wyn-cmd/Pagewren
Source0:        %{url}/releases/download/v%{version}/%{name}-%{version}.tar.gz

BuildRequires:  gcc-c++
BuildRequires:  cmake >= 3.20
BuildRequires:  ninja-build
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
Pagewren is a lightweight, battery-efficient EPUB reader for Linux, built with
GTK4 and libadwaita. It offers a cover-grid library with reading progress, a
paginated reading pane with adjustable text, light/dark/sepia themes, animated
page turns, bookmarks and a table of contents. The crengine rendering engine is
vendored and linked statically, so the package has no crengine dependency.

%prep
%autosetup

%build
%cmake -G Ninja -DCMAKE_BUILD_TYPE=Release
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
%{_datadir}/pagewren/epub.css

%changelog
* Wed Dec 02 2026 Pagewren contributors <wyn-cmd@users.noreply.github.com> - 0.5.0-1
- Release 0.5.0: library, reader, themes, page-turn animation, bookmarks
  and packaging

* Wed Dec 02 2026 Pagewren contributors <wyn-cmd@users.noreply.github.com> - 0.1.0-1
- Initial package: library, reader, themes, page-turn animation and bookmarks
