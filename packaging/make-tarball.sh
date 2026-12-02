#!/bin/sh
# Build the release tarball used by packaging/fedora/pagewren.spec and
# packaging/debian/. The tarball must contain the vendored crengine checkout
# (a git submodule), which a plain `git archive` of the repository leaves out.
#
# Committed trees only: tree and submodule must be committed first.
# Usage: packaging/make-tarball.sh [output.tar.gz]
set -eu

cd "$(dirname "$0")/.."

version=$(sed -n 's/^project(pagewren VERSION \([0-9][0-9.]*\).*/\1/p' CMakeLists.txt | head -n 1)
if [ -z "$version" ]; then
  echo "make-tarball: cannot read project version from CMakeLists.txt" >&2
  exit 1
fi

name="pagewren-$version"
out=${1:-"$name.tar.gz"}

if ! git diff --quiet || ! git diff --cached --quiet; then
  echo "make-tarball: working tree has uncommitted changes; commit them first" >&2
  exit 1
fi
if [ -n "$(git submodule status --recursive | grep -E '^[+-]' || true)" ]; then
  echo "make-tarball: crengine submodule is not initialized at its recorded commit" >&2
  exit 1
fi

{
  git archive --format=tar --prefix="$name/" HEAD
  git -C third_party/crengine archive --format=tar --prefix="$name/third_party/crengine/" HEAD
} | gzip -9n > "$out"

echo "wrote $out"
