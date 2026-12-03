#!/bin/sh
# Build Pagewren.AppImage inside a Debian trixie container (glibc 2.41 sets the minimum host glibc).
#
#   packaging/appimage/build.sh            # needs podman or docker; writes dist/Pagewren-<version>-<arch>.AppImage
#
# Inside the container (PAGEWREN_IN_CONTAINER=1) it does the actual build; CI runs it that way in a trixie job
# container with PAGEWREN_SRC set to the checkout. WordNet is not bundled.
set -eu

root=$(cd "$(dirname "$0")/../.." && pwd)

if [ -z "${PAGEWREN_IN_CONTAINER:-}" ]; then
  engine=${CONTAINER_ENGINE:-$(command -v podman || command -v docker || true)}
  [ -n "$engine" ] || { echo "need podman or docker" >&2; exit 1; }
  exec "$engine" run --rm --device /dev/fuse --security-opt label=disable \
    -e PAGEWREN_IN_CONTAINER=1 -v "$root:/src" -w /src debian:trixie \
    sh /src/packaging/appimage/build.sh
fi

src=${PAGEWREN_SRC:-/src}   # CI sets this to the checkout; the local launcher mounts the tree at /src
mkdir -p "$src/dist"       # dist/ is ignored, so a fresh checkout has no output directory
arch=$(uname -m)
apt-get update
apt-get install -y --no-install-recommends \
  build-essential cmake ninja-build pkg-config git ca-certificates wget file patchelf \
  desktop-file-utils appstream squashfs-tools zsync librsvg2-common \
  libgtk-4-dev libadwaita-1-dev libsqlite3-dev libfreetype-dev libfribidi-dev libharfbuzz-dev \
  libfontconfig-dev zlib1g-dev libpng-dev libjpeg-dev libunibreak-dev libwebp-dev \
  libutf8proc-dev libxxhash-dev

tools=/opt/appimage-tools
mkdir -p "$tools"
fetch() { [ -x "$tools/$1" ] || { wget -q -O "$tools/$1" "$2"; chmod +x "$tools/$1"; }; }
fetch linuxdeploy "https://github.com/linuxdeploy/linuxdeploy/releases/download/continuous/linuxdeploy-$arch.AppImage"
fetch linuxdeploy-plugin-gtk.sh "https://raw.githubusercontent.com/linuxdeploy/linuxdeploy-plugin-gtk/master/linuxdeploy-plugin-gtk.sh"
fetch linuxdeploy-plugin-appimage "https://github.com/linuxdeploy/linuxdeploy-plugin-appimage/releases/download/continuous/linuxdeploy-plugin-appimage-$arch.AppImage"

# AppImages need FUSE to run; inside a container extract-and-run avoids that.
export APPIMAGE_EXTRACT_AND_RUN=1
export PATH="$tools:$PATH"

build=/tmp/pagewren-build
appdir=/tmp/Pagewren.AppDir
rm -rf "$build" "$appdir"
git config --global --add safe.directory "$src"
cmake -S "$src" -B "$build" -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build "$build"
DESTDIR="$appdir" cmake --install "$build" --prefix /usr

version=$(sed -n 's/^project(pagewren VERSION \([0-9][0-9.]*\).*/\1/p' "$src/CMakeLists.txt")
# appimagetool wants the icon at the top level of the AppDir (it derives .DirIcon from it).
cp "$appdir/usr/share/icons/hicolor/256x256/apps/io.github.wyn-cmd.Pagewren.png" "$appdir/"

export DEPLOY_GTK_VERSION=4
export LINUXDEPLOY_OUTPUT_VERSION="$version"
export VERSION="$version"
export OUTPUT="$src/dist/Pagewren-$version-$arch.AppImage"

linuxdeploy --appdir "$appdir" \
  --desktop-file "$appdir/usr/share/applications/io.github.wyn-cmd.Pagewren.desktop" \
  --icon-file "$appdir/usr/share/icons/hicolor/256x256/apps/io.github.wyn-cmd.Pagewren.png" \
  --plugin gtk --output appimage
echo "built $OUTPUT"
