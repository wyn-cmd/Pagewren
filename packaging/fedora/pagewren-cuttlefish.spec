Name:           pagewren-cuttlefish
Version:        0.9.6.2
Release:        1%{?dist}
Summary:        Lightweight e-book reader (EPUB, MOBI, AZW3, CBZ) with Cutefish UI

License:        GPL-3.0-or-later
URL:            https://github.com/wyn-cmd/Pagewren
Source0:        %{url}/releases/download/v%{version}/pagewren-%{version}.tar.gz

BuildRequires:  gcc-c++
BuildRequires:  cmake >= 3.20
BuildRequires:  ninja-build
BuildRequires:  cutefish-toolkit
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
Requires:       cutefish-toolkit

%description
Pagewren (Cuttlefish edition) is a lightweight e-book and comic reader for Linux
built with the native CutefishToolkit UI library and crengine, with no GTK4 or
libadwaita dependency. It reads EPUB, MOBI, AZW3, and CBZ books and shares the
same SQLite library and settings as the GTK4 edition.

%prep
%autosetup -n pagewren-%{version}

%build
%cmake -G Ninja -DCMAKE_BUILD_TYPE=Release -DPAGEWREN_FRONTEND=Cuttlefish
%cmake_build

%install
%cmake_install

%check
ctest --test-dir %{_vpath_builddir} --output-on-failure
desktop-file-validate %{buildroot}%{_datadir}/applications/io.github.wyn-cmd.Pagewren.Cuttlefish.desktop

%files
%license LICENSE
%{_bindir}/pagewren-cuttlefish
%{_datadir}/applications/io.github.wyn-cmd.Pagewren.Cuttlefish.desktop
%{_metainfodir}/io.github.wyn-cmd.Pagewren.metainfo.xml
%{_datadir}/icons/hicolor/scalable/apps/io.github.wyn-cmd.Pagewren.svg
%{_datadir}/icons/hicolor/128x128/apps/io.github.wyn-cmd.Pagewren.png
%{_datadir}/icons/hicolor/256x256/apps/io.github.wyn-cmd.Pagewren.png
%{_datadir}/pagewren/epub.css
%{_datadir}/pagewren/hyph/

%changelog
* Mon Dec 28 2026 Pagewren contributors <wyn-cmd@users.noreply.github.com> - 0.9.6.2-1
- Initial Cuttlefish edition RPM package built against CutefishToolkit
