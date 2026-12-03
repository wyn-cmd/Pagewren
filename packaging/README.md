# Packaging

Pagewren is built with CMake and installs into the standard GNU layout:

| Path | File |
| --- | --- |
| `$bindir` | `pagewren` |
| `$datadir/applications` | `io.github.wyn-cmd.Pagewren.desktop` |
| `$datadir/metainfo` | `io.github.wyn-cmd.Pagewren.metainfo.xml` |
| `$datadir/icons/hicolor/scalable/apps` | `io.github.wyn-cmd.Pagewren.svg` |
| `$datadir/pagewren` | `epub.css` (crengine stylesheet, read at runtime) |

crengine is vendored (`third_party/crengine`) and linked statically. Packages
declare only system libraries, not a crengine package. crengine's optional
features are pinned in the top-level `CMakeLists.txt` so that every package
build depends on the same libraries (see "Runtime dependencies" below).

The desktop entry uses `Exec=pagewren --add %U`: a file opened from a file
manager is imported into the library and the library copy is read, as specified
in the decision log. `pagewren book.epub` from a terminal still reads in place.

## Source tarball

Release tarballs must include the crengine submodule; GitHub's automatic
"source" archives do not. After committing everything, run:

```sh
packaging/make-tarball.sh            # writes pagewren-<version>.tar.gz
```

and attach the result to the release (or put it in `~/rpmbuild/SOURCES` and in
the Debian `orig` tarball location).

## Fedora and openSUSE (RPM)

```sh
packaging/make-tarball.sh
cp pagewren-*.tar.gz ~/rpmbuild/SOURCES/
rpmbuild -ba packaging/fedora/pagewren.spec
```

The spec also builds the `pagewren-wordnet` subpackage (the WordNet dictionary for Define). Put
`WordNet-3.0.tar.gz` from <https://wordnetcode.princeton.edu/3.0/WordNet-3.0.tar.gz> in
`~/rpmbuild/SOURCES` as well (the spec checks its sha256; `python3` is needed to build). The DEB
package does not include WordNet yet.

The spec uses only `pkgconfig(...)` BuildRequires, so the same file works on
openSUSE. `%check` runs `desktop-file-validate` and `appstreamcli validate`.
AppStream warns that the project's app id (`io.github.wyn-cmd.Pagewren`) has a
hyphen in the reverse-DNS part; this is a warning, not an error, and the app id
is fixed by decision 0.3, so the check fails only on `E:` lines.

## Debian and Ubuntu (DEB)

The packaging directory lives in `packaging/debian`; Debian tooling expects it
at the source root. Build from a source tree (or unpacked release tarball):

```sh
ln -s packaging/debian debian        # or: cp -a packaging/debian .
dpkg-buildpackage -us -uc -b
```

Build dependencies are listed in `packaging/debian/control`. harfbuzz 8.0 and
libunibreak 6.0 or newer are required, so Debian trixie / Ubuntu 24.10 or newer
are the baseline for this package.

The package is architecture-dependent (`any`) and relies on
`${shlibs:Depends}` for the runtime library list; no manual dependency list is
needed.

## Runtime dependencies

`readelf -d` on the installed binary is the source of truth. With the pinned
feature set it needs:

- GTK 4 and libadwaita
- SQLite 3
- fontconfig, FreeType, FriBidi, HarfBuzz
- zlib, libpng, libjpeg-turbo, libwebp, libunibreak, libutf8proc, xxhash

Markdown (md4c), zstd, LunaSVG and the CHM/antiword readers are disabled because
Pagewren does not use them for EPUB.

## AppImage

`packaging/appimage/build.sh` builds an AppImage in a Debian trixie container
(needs podman or docker) and writes `dist/Pagewren-<version>-<arch>.AppImage`.
It fetches linuxdeploy and its GTK plugin at build time; WordNet is not bundled.
The engine looks for `epub.css` relative to the executable first so the AppImage
works when mounted at a random path.

## Continuous integration

`.github/workflows/rpm.yml` builds the RPM in a Fedora 45 container,
`.github/workflows/deb.yml` builds the DEB on Debian trixie and
`.github/workflows/appimage.yml` builds an AppImage on Debian trixie (Ubuntu
24.04 has libunibreak 5.1, below crengine's 6.0 requirement). They run on a
`v*` tag and can be started manually from the Actions tab; on a tag they attach
the artifacts to the matching GitHub release. A manual run can pass the `tag`
input (for example `v0.5.0`) to attach to an existing release. They also check
that the tag (without the leading `v`) equals the project version in
`CMakeLists.txt`.

## Verification without installing

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
DESTDIR=/tmp/pagewren-stage cmake --install build --prefix /usr
```

`stage/usr/share/pagewren/epub.css` must exist. The engine looks for the
stylesheet in `<datadir>/pagewren` first and falls back to the source checkout
only when the build is not installed, so a missing installed stylesheet shows
up as `engine: warning: epub.css not found ...` on stderr.
