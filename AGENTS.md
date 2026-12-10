# Repository guidance

## Python

- `data/wordnet/make-stardict.py` is the only Python file. Keep it: CMake and the RPM spec use it to build the optional WordNet StarDict dictionary.
- Do not write Python docstrings. Use `#` comments for module, function and inline documentation. A plain string constant is fine for a runtime usage message.

## Commits and pull requests

- Commit as `wyn-cmd <wyn-cmd@users.noreply.github.com>` with no `Co-authored-by` trailers.
- Keep prose plain and technical. Avoid marketing wording such as "battery-efficient" and formulaic AI phrasing.
- Do not commit build output: `build/`, `test-books/` and `dist/` are ignored.
- Releases bump the version in `CMakeLists.txt`, RPM and DEB metadata, AppStream and README, then tag the merge commit on `main` as `vMAJOR.MINOR.PATCH`.
