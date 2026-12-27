# Pagewren

A lightweight, efficient e-book reader for Linux with separate GTK4 and Cuttlefish editions sharing the same C++ core and crengine renderer.

Project site: <https://wyn-cmd.github.io/Pagewren/>.
Licensed under the GNU General Public License, version 3 or later. See [LICENSE](LICENSE).
The design, priorities and decision log are in [SPEC.md](SPEC.md).

## Editions

| Edition | UI toolkit | Binary | Launcher name | How to verify |
| --- | --- | --- | --- | --- |
| GTK4 | GTK4 and libadwaita | `pagewren` | Pagewren | `ldd $(which pagewren) \| grep -E 'gtk\|adwaita'` |
| Cuttlefish | CutefishToolkit | `pagewren-cuttlefish` | Pagewren (Cuttlefish) | `ldd $(which pagewren-cuttlefish) \| grep cutefish` |

Both editions read EPUB, MOBI, AZW3, and CBZ books and share the same SQLite library and settings.

## Quick install

Prebuilt RPM, DEB, and AppImage packages on the [latest release](https://github.com/wyn-cmd/Pagewren/releases/latest) currently ship the GTK4 edition.

- Fedora / openSUSE (RPM) downloads `pagewren-0.9.6.2-1.fc45.x86_64.rpm` and installs with `sudo dnf install ./pagewren-0.9.6.2-1.fc45.x86_64.rpm`
- Debian / Ubuntu (DEB) downloads `pagewren_0.9.6.2-1_amd64.deb` and installs with `sudo apt install ./pagewren_0.9.6.2-1_amd64.deb`
- AppImage downloads `Pagewren-0.9.6.2-x86_64.AppImage`, marks it executable with `chmod +x Pagewren-0.9.6.2-x86_64.AppImage`, and runs `./Pagewren-0.9.6.2-x86_64.AppImage`
- Cuttlefish edition builds from source below with `-DPAGEWREN_FRONTEND=Cuttlefish` on a system with `cutefish-toolkit` installed

## Build

Dependencies (Fedora names): `gcc-c++ cmake ninja-build gtk4-devel libadwaita-devel
sqlite-devel fontconfig-devel freetype-devel harfbuzz-devel fribidi-devel zlib-devel
libpng-devel libjpeg-turbo-devel libwebp-devel libunibreak-devel libutf8proc-devel
xxhash-devel`. Debian/Ubuntu equivalents are listed in `packaging/debian/control`.

crengine is vendored in `third_party/crengine` (a git submodule) and built
statically:

```sh
git submodule update --init --recursive
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
```

Pagewren supports two separate UI frontends that share the same core and rendering engine. Use `-DPAGEWREN_FRONTEND=GTK4` (the default) for the GTK4 and libadwaita edition (`src/ui/`, binary `pagewren`), `-DPAGEWREN_FRONTEND=Cuttlefish` for the Cutefish UI edition (`src/ui_cuttlefish/`, binary `pagewren-cuttlefish`, built against `CutefishToolkit`), or `-DPAGEWREN_FRONTEND=Both` to build both together.

```sh
cmake -S . -B build-cuttlefish -G Ninja -DCMAKE_BUILD_TYPE=Release -DPAGEWREN_FRONTEND=Cuttlefish
cmake --build build-cuttlefish
```

Pagewren reads EPUB, MOBI and AZW3. AZW3 (Kindle KF8) books are converted to EPUB on first open by
`src/core/kf8.cpp` and cached under `~/.cache/pagewren/kf8`; DRM-protected books are not supported.
`build/src/tools/er-kf8 book.azw3 out.epub` runs the conversion by itself.

Run the app from the build tree with `build/src/ui/pagewren`, or read a book
directly with `build/src/ui/pagewren book.epub`. Developer checks:

```sh
ctest --test-dir build --output-on-failure
build/src/tools/er-check book.epub    # position restore, re-layout, TOC, bookmarks
build/src/tools/er-dump book.epub 1 page.png
```

## Install

```sh
cmake --install build --prefix /usr/local   # or a staging DESTDIR for packages
```

This installs the binary, the desktop entry, the AppStream metainfo, the
scalable icon and crengine's `epub.css` under the standard GNU data
directories.

## Packaging

RPM (Fedora/openSUSE) and DEB (Debian/Ubuntu) packaging lives in `packaging/`,
with build, tarball and dependency notes in [packaging/README.md](packaging/README.md):

```sh
packaging/make-tarball.sh
rpmbuild -ba packaging/fedora/pagewren.spec
```

For Debian, place `packaging/debian` at the source root as `debian/` and run
`dpkg-buildpackage -b`. An AppImage can be built with `packaging/appimage/build.sh`
(needs podman or docker).

## Releases

Releases are tagged `vMAJOR.MINOR.PATCH`. Pushing the tag runs the RPM, DEB and
AppImage workflows, which attach the built packages to that release (see
[packaging/README.md](packaging/README.md)). Current release is **0.9.6.2**.
