# Pagewren: Specification (draft 0.1)

Pagewren is the working name of the EPUB reader described here. Binary: `pagewren`.

Status: draft. Assumptions are marked "Assumption" and should be confirmed before implementation.

## 1. Goal

Pagewren is a lightweight, efficient EPUB reader for Linux, with a smooth, modern interface similar in feel to macOS Books: library view, clean reading pane, page-turn animation, and quick text controls.

## 2. Priorities (in order)

1. Battery life and efficiency: near-zero CPU and GPU use when idle, no polling, no background work while reading.
2. Smooth, modern UI: animations at display refresh rate, but only while a transition is running.
3. Small footprint: low memory, small install size, minimal runtime dependencies.
4. Feature depth: reflowable EPUB reading, bookmarks, and themes. Sync, store and cloud features are out of scope.

## 3. Scope

### In scope (v1)

- Reflowable EPUB 2 and EPUB 3 (text, images, basic CSS).
- Library view: book covers, titles, authors, reading progress.
- Add books by file picker or drag and drop; the library is a local folder or index.
- Reading view: paginated layout, font family and size, line spacing, margins, justification.
- Themes: light, dark, sepia. Follow the GNOME system light or dark setting.
- Page turn: keyboard, mouse click or scroll, touchpad swipe. Page-turn animation (short slide or fold), which can be switched off in settings and is on by default.
- Table of contents navigation.
- Save and restore reading position per book.
- Bookmarks (add, list, jump).

### Out of scope (v1)

- Sync across devices, cloud accounts, online stores.
- Fixed-layout EPUB (comics, complex picture books).
- DRM-protected books.
- Highlights, notes and dictionary lookup (candidates for v2).
- Windows and macOS builds.
- PDF, MOBI, CBZ.

## 4. Platform and dependencies

- Target: Linux desktops running GNOME or any GTK4-based desktop.
- Language: C++ (C++17 or later, Assumption).
- UI toolkit: GTK4. Use libadwaita for GNOME-style widgets and light and dark styling, if available on the target system.
- Rendering engine: crengine (the C++ engine used by Cool Reader and KOReader) for EPUB parsing and layout. Use it as a library, not as a separate process.
- Build system: CMake (Assumption).
- Single instance: the app is a unique GApplication. Opening a second book from the command line or file manager opens a new window in the running process, which shares GTK state and heap instead of starting another process.
- Packaging: RPM (Fedora and openSUSE) and DEB (Debian and Ubuntu), with runtime dependencies declared in each package. crengine is vendored and linked statically, so packages depend only on system libraries (see section 9, question 2).
- Flatpak is a secondary option for distribution to other distributions (Assumption, to decide later).

### Dependency notes

- gtk4 and libadwaita are available as system packages on Fedora and Debian-based systems.
- crengine may not be packaged in Fedora or Debian repositories. Confirm this before deciding whether to vendor it as a git submodule or package it separately.
- crengine is GPL-2.0-or-later (see question 1), so Pagewren is GPL-3.0-or-later. The combined work cannot be closed-source.

## 5. Architecture (initial sketch)

Three layers:

1. Core (C++, no GTK): library index, reading state, bookmarks, settings. Persists to a small local file, such as SQLite or a JSON file in XDG config and data directories.
2. Engine adapter: wraps crengine. Opens an EPUB, produces page layout, renders a page to a surface, and returns a table of contents. This is the only layer that touches crengine.
3. UI (GTK4): library view, reading view, settings and page-turn animation. Calls the core and the engine adapter. Does not call crengine directly.

## 6. Battery and performance requirements

- Idle with the reader open and no input: no timers, no redraws, no wakeups. Verify with `powertop` and `perf`.
- Page turn: animation runs only during the transition, around 250 to 300 ms, and then stops. Use GTK's frame clock, not a manual timer.
- Animation technique: render the current and next pages to textures once, then animate a GPU transform on those textures. Do not re-layout text per frame.
- Layout (revised 2026-12-02, decision 0.4): crengine lays out the whole book at once and has no per-chapter layout, so the earlier chapter-at-a-time plan is dropped. Opening, resizing and changing text size run whole-book layout on a worker thread; the UI shows "Opening…" or "Reflowing…" (only if it takes longer than 250 ms) and ignores input until it finishes. Resize is debounced (150 ms) so dragging a window edge does not queue a layout per frame.
- Rendering one page runs on the main thread. Heavy work (opening a large book, building the library index) runs on a worker thread.
- Redraws are triggered only by input, a state change or an animation frame.
- Targets (to be measured, not assumed):
  - Idle CPU: under 0.1 percent over one minute.
  - Page turn: under 5 percent CPU for the transition.
  - Memory with one book open (Assumption, set 2026-12-02 from measurements): under 128 MB resident (RSS) when the reader is the only GTK4 process; under 64 MB proportional (PSS) when GTK4 libraries are already shared with other running GTK4 apps. Cairo software renderer is not used; the default GPU renderer is.
  - Cold start to library: under 1 second on this machine (Assumption).

## 7. UI and interaction

- Look and feel: close to macOS Books. A clean library grid of covers, a minimal reading view with generous margins, and a unobtrusive toolbar that hides while reading.
- Reading view: full-height page, no visible chrome by default. Click or tap the centre to show controls, and hide them after a few seconds of inactivity.
- Animations: short and smooth. Respect the GNOME setting to reduce motion, if available.
- Keyboard: arrows and space to turn pages, Ctrl+plus and Ctrl+minus to change size, Ctrl+B to bookmark, Ctrl+F to find (v2 if find is hard).
- Accessibility: keyboard navigation for all controls, sufficient contrast in all themes, and text scaling.

## 8. Milestones

1. Prototype: open an EPUB with crengine and show one page in a GTK4 window. Measure idle CPU with this prototype before adding features.
2. Reader core: pagination, page turns, position saving, table of contents.
3. Library: cover grid, add books, reading progress.
4. Animation and polish: page-turn animation (including touchpad-driven; a setting, on by default, off when GNOME reduce-motion is set), themes, dark mode, controls auto-hide.
5. Bookmarks: add (Ctrl+B), list and jump, stored per book in the database, with a marker on the page. Added 2026-12-02: bookmarks are in v1 scope (section 3) but were not assigned to a milestone.
6. Packaging: RPM and DEB builds with declared dependencies, tested on Fedora 45 and one Debian-based system.
7. Measurement: run the battery and performance checks in section 6 and record the results in this file.

## 9. Open questions

1. Is crengine's licence compatible with the distribution plan? Checked 2026-12-02 against third_party/crengine at a459d92: crengine's own code is GPL-2.0-or-later (README.TXT says "GPL version 2"; source headers say "GNU General Public License", some add "version 2 or any later"). Linking it makes the combined reader GPL; it cannot be closed-source. Vendored thirdparty/ code has its own licences (UnRAR is freeware with a no-recreate-RAR clause; chmlib is LGPL-2.1; antiword is GPL; libpng, zlib, freetype, libjpeg and sqlite are permissive or public domain) and CMake currently disables antiword and chmlib. Not legal advice; confirm the per-file headers before shipping. Resolved for open-source distribution under GPL: crengine's headers point at a GPL-2.0-or-later COPYING, antiword is GPL-2.0-or-later and chmlib LGPL-2.1-or-later, so a GPL-3.0-or-later combined work is permissible. gtk4 and libadwaita are LGPL.
2. Resolved 2026-12-02: crengine is vendored and statically linked into the Pagewren binary, built from third_party/crengine. Packages depend on system gtk4, libadwaita, sqlite, fontconfig, freetype, harfbuzz, fribidi, zlib, libpng, libjpeg, libwebp, libunibreak, libutf8proc and xxhash (the rpm/deb generators derive this list from the binary). crengine's optional features are pinned in CMakeLists.txt so builds do not pick up md4c, zstd, LunaSVG, chmlib or antiword by accident. This is broader than the earlier "gtk4, libadwaita, sqlite and fontconfig" assumption; packaging notes are in section 17. Assumption, not yet verified: Fedora and Debian do not package crengine. Cost accepted: crengine fixes reach users only when Pagewren is rebuilt and released.
3. Resolved 2026-12-02: open source under GPL-3.0-or-later (see question 1). Full text in LICENSE, SPDX identifiers in the source files.
4. Should the reading view support fixed-layout EPUB in a later version?
5. Target minimum GNOME or GTK4 version? (Affects which libadwaita APIs can be used.)
6. Resolved: gcc (GCC) 16.2.1 20261029 (Red Hat 16.2.1-3); cmake version 4.3.0; 1.13.2. Builds as C++17 with CMake 3.20 or later.

## 10. Risks

- crengine is GPL, so Pagewren has to stay GPL, and its maintenance is outside our control. Mitigation: keep the adapter layer thin so the engine can be swapped.
- Complex EPUB CSS may render poorly. Mitigation: test with a set of real books and document unsupported features.
- Animation smoothness on older GPUs. Mitigation: fall back to a simple fade if frames drop.
- Learning curve: C++ and GTK4 are new to the developer. Mitigation: start with the milestone 1 prototype before designing the full app.

## 11. Decisions log

- 0.1: Linux-only, GTK4 and C++ chosen. Windows and macOS out of scope for v1.
- 0.1: crengine chosen as the rendering engine over WebKitGTK, for lower resource use.
- 0.1: Battery efficiency ranked above feature depth and visual effects.
- 0.2: Open source under GPL, because crengine is GPL. Closed-source distribution is not an option.
- 0.2: Keep libadwaita (about 1 MB PSS over plain GTK4). Do not use the Cairo software renderer; keep the default GPU renderer for the page-turn animation.
- 0.2: Memory targets set to 128 MB RSS alone and 64 MB PSS alongside other GTK4 apps.
- 0.2: Application named Pagewren (binary `pagewren`). Internal namespace `er` and the `er_*` library names are unchanged.
- 0.2: Unique single-process application so several books share one GTK heap.
- 0.3: GPL-3.0-or-later for the project; crengine's "or later" terms and the LGPL/GPL+ dependencies allow it.
- 0.3: Application id is io.github.wyn-cmd.Pagewren, matching where the project is hosted.
- 0.4: Persistence is SQLite (`$XDG_DATA_HOME/pagewren/pagewren.db`, WAL mode, schema version in `PRAGMA user_version`), used by the core layer only.
- 0.4: Reading position is stored as an engine position string (crengine XPointer), not a page number, so it survives text-size and window-size changes. Saved on every page turn and chapter jump.
- 0.4: Whole-book layout runs on a worker thread with an "Opening…" state (see section 6). Showing the saved page first while laying out in the background was rejected as too complex for the gain.
- 0.4: The table of contents is a sidebar in overlay mode (it never resizes the page, because a resize forces a re-layout). Ctrl+T or the header button toggles it. Superseded by decision 0.7: the sidebar is now docked.
- 0.4: Text size (Ctrl+plus, Ctrl+minus, Ctrl+0) is part of milestone 2, stored globally. Other text settings and themes stay in milestone 4.
- 0.5: Adding a book copies the EPUB into the library (`$XDG_DATA_HOME/pagewren/books/<hash>.epub`); the original is never touched or watched. Removing a book from the library (with confirmation) deletes the copy, its cover thumbnail, its reading position and its library row. The same file added twice is detected by content hash and not duplicated.
- 0.5: Library metadata and a cover thumbnail (PNG, at most 300 x 450, in `covers/<hash>.png`) are read once at import and stored; the grid never opens a book to draw itself. The grid recycles its widgets, so only visible covers are decoded.
- 0.5: Opening a book from the command line (`pagewren book.epub`) reads it in place and does not add it to the library. Opening from a file manager adds it to the library and reads the library copy: the desktop entry (milestone 6) must use `Exec=pagewren --add %U`. Confirmed 2026-12-02. Schema version is now 2 (adds the `library` table).
- 0.4: Page-turn input in milestone 2: keys, click on the left or right third, mouse wheel (one turn per notch), touchpad left/right or up/down flick (one turn per flick), touch-screen swipe. Animated, finger-following touchpad swipe is milestone 4.
- 0.6: Page turn defaults to a slide; a 3D flip (the page turns about its spine edge with perspective and a shadow, built from GTK transforms, no shader) is a setting, as is "None". Animation is off whenever the desktop's `gtk-enable-animations` is off (GNOME reduce motion). Both animate two textures on the GPU and run on the frame clock only while a turn is in progress. If two frames in a row take over 40 ms, the turn finishes as a crossfade.
- 0.6: A touchpad swipe that is mostly horizontal follows the fingers and completes if released past 35 percent of the way (full travel is 40 percent of the page width); otherwise it springs back. Vertical flicks, wheel, keys, click zones and touch-screen swipes turn with the normal animation but do not follow the finger.
- 0.6: Themes are System, Light, Dark and Sepia. They set the libadwaita colour scheme for the whole app (Sepia uses the light style) and the page colours. Changing a theme or text setting re-flows the book (crengine applies colours on a fresh layout).
- 0.6: Preferences (Ctrl+, or the header button) hold theme, page turn, font, line spacing, margins and justification, stored as integer settings. Text size stays on Ctrl+plus and Ctrl+minus. The default font (Liberation Serif) leaves a book's own fonts alone; any other font choice overrides them with `!important`. Justification, when on, is forced the same way; when off the book's own alignment applies.
- 0.6: The reader header bar floats over the page and hides after 3 seconds without activity. It never resizes the page. Click the middle third, move the pointer to the top edge, or press Escape to show or hide it. It stays up while the contents sidebar is open or the pointer is over it.
- 0.7: Bookmarks are stored per book in the database (schema version 3, `bookmarks` table keyed by the book copy's path), each with an engine position string, the chapter title and the first words of the page. Ctrl+B or the header button toggles one on the current page; a red ribbon in the page's top-right corner marks bookmarked pages (drawn into the page image, so it turns with the page). The sidebar's Bookmarks tab lists them in page order, with delete. Removing a book from the library deletes its bookmarks.
- 0.7: The contents sidebar is docked, not an overlay, and stays open while reading (revises 0.4). To avoid re-laying out the whole book each time it opens, the page is a column centred in the reading area and capped at 860 px at the default text size (proportional to text size, never under 700 px). In a window wide enough for both, docking shifts the column and does not re-flow; in a narrower window the column shrinks and the book re-flows.
- 0.8: crengine is vendored and statically linked, not packaged separately (see section 9, question 2). RPM and DEB packages declare only system dependencies.
- 0.7: Releasing a touchpad swipe at more than 500 scroll units per second in the swipe direction completes the turn even short of 35 percent (a fling); a fast release the other way cancels it.
- 0.9: Packaging installs `pagewren` to bindir, `epub.css` to `<datadir>/pagewren`, and the desktop entry, AppStream metainfo and scalable icon under their standard freedesktop paths. The engine reads the installed stylesheet and falls back to the crengine checkout only when uninstalled. crengine features are pinned (freetype, harfbuzz, fribidi, jpeg, png, webp, unibreak, utf8proc and zlib on; md4c, zstd, LunaSVG, chmlib and antiword off) so RPM and DEB builds depend on the same libraries. Release tarballs must include the crengine submodule; `packaging/make-tarball.sh` assembles one.

## 12. Milestone 1 results (2026-12-02)

Measured with the prototype on real EPUBs, 60 s idle after 15 s warm-up, Wayland session, GTK 4.24.2, libadwaita 1.10.0.

- Idle CPU: 0 ticks (10 ms each) over 60 s on a 526-page and a 7,079-page book. Under the 0.1 percent target.
- Wakeups: 1 context switch in 60 s. No timers or polling.
- Memory, 526-page book: RSS 116 MB, PSS 55 MB. Bare window with no book: RSS 90 MB. A 7,079-page book: RSS 154 MB.
- Open and first layout: 526-page book about 0.1 s; 7,079-page book 0.9 to 1.4 s to open plus 1.5 to 2.3 s for whole-book layout. Whole-book layout on the main thread is the main cost to remove in milestone 2.
- Page render: about 3 to 10 ms.
- crengine warns that its storage limits are exceeded on the 7,079-page book (cre_storage_size_factor).
- Not yet measured: cold start to library (no library yet), page-turn CPU (no animation yet).

## 13. Milestone 2 notes (2026-12-02)

Built: SQLite store (src/core/store.*), engine position/TOC/re-layout API, reader window with contents sidebar, page indicator, text size, and the input methods in decision 0.4. Checks: `ctest` runs the store test; `er-check book.epub` checks position restore, position-preserving re-layout and TOC jumps (passes on 15 real books).

Known limits:

- crengine's font manager is process-global, so every engine call takes a process-wide lock. A long layout in one window (opening or reflowing a very large book) delays page turns in another window until it finishes.
- Input handlers (click zones, wheel, flick, swipe, sidebar, text size keys) have not been exercised by a person yet. The flick threshold (40 scroll units) is a guess and needs tuning on a real touchpad.
- The contents list is a plain list box built on first open. It is fine for hundreds of entries; a book with several thousand may open the sidebar slowly.
- Not yet re-measured: idle CPU, memory and page-turn CPU with the milestone 2 code (milestone 6).

## 14. Milestone 3 notes (2026-12-02)

Built: library window (src/ui/library.*) with a cover grid, reading progress ("New", "N% read", "Finished"), add by file picker (Ctrl+O, several files at once) or drag and drop, remove with confirmation (the "..." button on a card, right-click, long-press, or the Delete key), and an empty state. Import (hash, copy, read metadata and cover) runs on a worker thread, one book at a time, with a spinner that exists only while importing. Core: schema v2 and library queries in src/core/store.*; `Engine::readInfo` in the engine adapter. Opening a book that is already open presents its window instead of opening a second one. Closing the library window while books are open keeps the app running; running `pagewren` again shows it. `pagewren --add book.epub` imports then opens the library copy (the library window is shown behind the reader).

Checks: `ctest` (store test covers add, duplicate rejection, progress join, remove deleting copy and cover, and the v1 to v2 upgrade); `er-check` now also reads metadata and a cover; all 44 real EPUBs in a test folder pass, and at least 16 of them have no cover (they get the title-tile fallback). Import, grid, progress display, removal and opening a book were exercised in the real app on X11 (through Xwayland) with a throwaway data directory.

Known limits:

- The file picker, the drop target, the remove dialog buttons, right-click and long-press have not been exercised by a person. Only the code paths behind them were driven.
- Metadata is read once at import. A book with no title falls back to the file name; one with no cover shows its title on a plain tile.
- The same content with a different file name counts as a duplicate; a re-saved or re-exported EPUB does not.
- Importing parses the whole book (up to about 1.4 s for a very large one) and holds the engine lock, so it delays page turns in an open reader for that time.
- Not yet measured: cold start to library, idle CPU and memory with the library open (milestone 6). Only visible covers are held in memory, at about 0.5 MB each.

## 15. Milestone 4 notes (2026-12-02)

Built: `ErPageView` (src/ui/pageview.*), a GtkWidget that draws a page texture and animates slide, flip and crossfade turns; preferences (src/ui/prefs.*, preferences.cpp); engine support for font family, line spacing, justification and live colours (`Engine::apply(w, h, EngineSettings)`); auto-hiding controls in the reader. Library and reader share the colour scheme.

Checks: `ctest` passes. `er-check` now also covers a dark theme re-layout (background pixel, page count, position kept), a font change and the first `goToPage` after a re-layout; it passes on 15 real EPUBs. Fixed along the way: the first `goToPage` after any re-layout was ignored by crengine, which would have broken Home and End after a text size change (the engine now settles its position at the end of `apply`).

Known limits:

- Nothing in the animation or input code has been seen or felt by a person: slide and flip rendering, flip direction and shadow, the finger-following swipe thresholds (40 and 35 percent are guesses), the controls auto-hide and the preferences dialog were only compiled and run without errors. No screenshot tool worked in this environment.
- Dragging with a touch screen does not follow the finger; it uses a swipe gesture and the normal animation.
- A theme or text change re-flows the whole book: a second or more on a very large book, with the "Reflowing…" state.
- Overriding a book's fonts with `!important` also replaces fonts used for headings and code.
- Not yet measured: page-turn CPU and idle CPU with the animation code (milestone 6). The tick callback is added only while a turn runs and removed when it ends.

## 16. Milestone 5 notes (2026-12-02)

Built: bookmarks (store, engine `pageOfPosition` and `pageSnippet`, ribbon, Bookmarks tab, Ctrl+B and header toggle), the docked tabbed sidebar, and the capped, centred reading column (`ErPageView` reports the column size, not the widget size). `ctest` covers bookmark add, list, remove, cascade on library removal and the schema 2 to 3 upgrade. `er-check` covers `pageOfPosition` and snippets and passes on 15 real EPUBs.

Known limits:

- Not seen by a person yet: the sidebar tabs and docking, the ribbon, the bookmark rows, Ctrl+B, and the centred column in a wide window.
- A bookmark is the top of the page when it was made. After a re-flow it marks whichever page now holds that spot, which may not start at it. Its stored chapter and snippet text do not change.
- Pressing Ctrl+B on a page removes every bookmark whose spot falls on that page.
- In a window too narrow for the column and the sidebar, opening the sidebar re-flows the book (a second or more on a very large one).
- The reading column cap is not a setting yet.

## 17. Milestone 6 notes (2026-12-02)

Built: CMake install rules for the binary, `epub.css`, the desktop entry (`Exec=pagewren --add %U`, EPUB MIME type), AppStream metainfo and a scalable icon. The engine reads the stylesheet from `<datadir>/pagewren` and falls back to the crengine checkout only in uninstalled builds. Packaging: `packaging/fedora/pagewren.spec` (also usable on openSUSE), `packaging/debian/` (debhelper with CMake and Ninja), `packaging/make-tarball.sh` (release tarball including the crengine submodule) and `packaging/README.md`.

Checks: `ctest` passes; `cmake --install` into a staging prefix produces the expected tree; `desktop-file-validate` passes; `appstreamcli validate` reports only the app-id hyphen warning (no errors); a scratch-prefix build rendered pages without an `epub.css` warning; `rpmbuild` produced `pagewren-0.1.0-1.fc45.x86_64.rpm`, whose own `%check` (ctest, desktop file, AppStream) passes, and its auto-generated Requires match the binary's direct shared-library dependencies.

Known limits:

- The DEB was built by the GitHub Actions workflow on Debian trixie, but not installed: this machine has no `dpkg-deb` or `debhelper`.
- Milestone 6's "tested on Fedora 45 and one Debian-based system" is now met at build level: the RPM was built locally on Fedora 45 and by CI, the DEB by CI on Debian trixie. Neither package was installed (no root), and Ubuntu 24.04 is below the libunibreak 6.0 baseline, so the DEB targets Debian trixie / Ubuntu 24.10 or newer.
- `er-check` was not re-run on real books: all three files in `test-books/` are 913-byte placeholders titled "Temporarily Down for Maintenance" (1 page), not EPUBs.
- AppStream warns `cid-rdns-contains-hyphen` for the app id `io.github.wyn-cmd.Pagewren`, which is fixed by decision 0.3. The metainfo has no screenshots, so software centres show a generic entry.
- Only an SVG icon is installed; there are no 128 or 256 px PNG fallbacks for environments that do not read scalable icons.
- The desktop entry uses `--add`, so every file-manager open copies the book into the library (decision 0.5); there is no "read in place" file-manager action.
- Release 0.5.0 is the first release whose RPM and DEB are built by the GitHub Actions workflows (`.github/workflows/rpm.yml` and `deb.yml`). Both builds passed and the RPM, DEB and vendored source tarball are attached to the v0.5.0 release.

## 18. Milestone 7 results (2026-12-02)

Machine: 16 logical CPUs, 32 GB RAM, Fedora 45, Wayland, release build from `build/`. Each run used a scratch `XDG_DATA_HOME` and `XDG_CONFIG_HOME`, so the real library was not touched. Books: "The Social Contract & Discourses" (507 KB EPUB) and "The Occult Book" (32 MB EPUB, 782 pages in the dark theme). CPU was read from `/proc/<pid>/stat` and `perf stat` (user time only, `task-clock:u`). Memory was read from `smaps_rollup` 15 s after launch.

| Target | Result | Verdict |
| --- | --- | --- |
| Idle CPU under 0.1 percent over one minute | After a 15 s settle, three 60 s windows per book: small book 0.004, 0.047 and 0.0004 percent; large book 0.036, 0.0005 and 0.012 percent. Zero wakeups were not verified. | Met |
| Memory with one book open, under 128 MB RSS | Small book 125 MB, large book 123 MB | Met, by 3 to 5 MB |
| Memory (PSS), under 64 MB | Small book 55 MB, large book 55 MB. Library with no book open: 28 MB. These PSS values were measured with no other GTK4 process running, so they are not the shared-library case the target describes. | Met, with that caveat |
| Page turn under 5 percent CPU for the transition | One person tapped Right on the small book for 40 s; 32 CPU bursts were seen, 10 to 30 ms of CPU each (mean 16 ms). Against a 250 to 300 ms transition that is about 3 to 10 percent, mean about 5.5 percent. | Not shown: at the limit |
| Cold start to library under 1 second | Not measured | Open |

Known limits:

- Page-turn CPU resolution is 10 ms (kernel clock ticks), so the mean of 16 ms per turn is uncertain by about a third. Only 40 s of keyboard turns on one small book were captured. Touchpad swipes, the large book and page turns while the sidebar is open were not measured. The 32 bursts exceed the roughly 20 taps counted, so some bursts may be other input (clicks, focus), and the per-turn figure could be lower.
- Idle CPU right after opening is not idle: the first seconds are whole-book layout (a 1.2 percent average over the first 30 s on the small book). The 0.1 percent target applies once layout has finished.
- `powertop` and `perf` wakeup counts were not captured. `perf stat` reported 0 context switches for the idle windows, but that counter covers user time only here and is not proof of zero wakeups.
- The first measurement pass in this milestone opened a file name that did not exist, so the app showed an error page. Those numbers were discarded; every figure above is from a run on a book confirmed to open with `er-check`.
- Cold start to library was not measured accurately. A coarse reading of about 2 s includes a 1 s sleep in the script and a one-second polling step, so it neither confirms nor refutes the 1 s target.
- Memory is close to its limit. Memory is 123 to 125 MB on both books, so a larger book or a text-size change could cross 128 MB. Library covers add about 0.5 MB each.

## 19. Post-milestone fixes (2026-12-02)

- Dark and sepia themes were defeated by books that paint their own page. A Project Gutenberg EPUB sets `body { background-color: white; color: black }`, so the dark theme showed a white page with black text. The engine stylesheet now clears element backgrounds and sets the text colour with `!important` whenever the page colour is not white; a white page keeps the book's own styling. A theme change now rebuilds the stylesheet (colour changes previously did not). Found by running `er-check` on real books: it failed on 2 of 44 (Gutenberg-derived) and now passes on all 44.
- Installed 128 and 256 px PNG icons next to the SVG (CMake install rules and the RPM `%files`). The DEB picks them up through the CMake install.
- `er-check` prints the actual top-left pixel when the dark-theme background assertion fails.
- Section 17's note that `er-check` was not re-run on real books is superseded: it was run on 44 real EPUBs on this machine.

Limits: the fix is verified by pixel assertion only. Nobody has looked at a dark-theme page yet, and the book's own table shading and link colours are flattened in dark and sepia themes. A book with a white page colour in a custom theme is out of scope. The "read in place" file-manager action was not done: it needs a second desktop entry whose placement in "Open With" depends on the desktop environment, so it needs a person to check.

## 20. v2 work: two-page spread (2026-12-02)

Section 3 listed highlights, notes and dictionary lookup as v2 candidates. Confirmed 2026-12-02: selection is a mouse drag (or touch long-press then drag), while a plain click or swipe still turns pages; a small popup over the selection offers colours, Add note, Copy and Define. A two-page "book view" was added to the same round.

Built (two-page spread):

- Engine: `EngineSettings::spread` lays out two facing pages in the viewport (crengine's two visible pages, counted singly). A turn moves a whole spread (page 400 to 402 in `er-check`), a spread starts on an even page, and position and bookmarks survive switching between one page and two. `er-check` covers all of this on real books; `er-dump` renders a spread when `ER_SPREAD` is set.
- UI: a "Pages" preference (Automatic, One page, Two pages). Automatic uses a spread when the page area is at least 1400 logical px wide, "Two pages" when it is at least 1000. The reading column cap doubles for a spread. The page label reads "N–M / total". Bookmark ribbons are drawn on the bookmarked page of the spread, and Ctrl+B adds or removes bookmarks for either page. A flip turn becomes a slide in a spread.

Limits: the spread was checked in the engine (rendered image looked right) and the app launches with the code, but no person has seen a spread in the real window. The default window is 900 px wide, so Automatic only shows two pages after the window is widened or maximised. Docking the sidebar in a window just wide enough can drop below the threshold and re-flow to one page. In a spread the left page shows no gutter shadow or spine, and the page-turn slide moves both pages together. Page numbers still count single pages.

## 21. v2 work: highlights and notes (2026-12-02)

Built:

- Store: schema 4 adds a `highlights` table (start and end engine positions, the highlighted text, an optional note, the chapter, a colour index 0 to 3). Highlights are deleted with their book. `ctest` covers add, list, colour and note changes (including a note with quotes and SQL text), removal, per-book separation, cascade on library removal and the 3 to 4 upgrade.
- Engine: `selectBetween` (words between two page-image points, either order, grown to whole words), `wordAt`, `rangeRects` (one rectangle per line, in page-image pixels, for the part of a range on the visible page or spread) and `pageOfRange`. `er-check` covers them on all 44 real books, including a spread and a re-layout. A drag end that lands on a picture falls back to the nearest text.
- UI: dragging with the mouse selects text; a plain click or touch swipe still turns pages. A popover offers four colours, Add or Edit note, Copy and (for an existing highlight) Remove. Clicking a highlight opens the same popover. Highlights are tinted into the page image, and a highlight with a note has an underline. Escape clears a selection, Ctrl+C copies it. A touch long-press selects a word. A "Notes" tab in the sidebar lists highlights in page order (text, note or chapter, page, colour bar), jumps on click and deletes. The sidebar tabs are icons only so three fit.

Checked by driving the real app in-process (an LD_PRELOAD script that emitted the key and gesture signals and saved widget snapshots, not committed): drag selection, whole-word snapping, the popover, creating a highlight in each colour, persistence in the database, the Notes tab, the note dialog (a note with "&" and "<test>" saved and shown as plain text), and a dark theme with highlights.

Limits:

- Never driven by a real pointer: the drag threshold (6 px), the touch long-press, and a drag that crosses a page edge in a spread. Touch cannot extend a selection beyond one word.
- A selection spanning two pages shows only the part on the visible page or spread; the whole range is stored.
- An edit to a highlight's range is not possible: remove it and select again.
- Highlight tint is drawn over the text at 42 percent opacity; legibility in the sepia theme was not looked at.
- There is no export of highlights and notes yet. Dictionary lookup is described in section 22.

## 22. v2 work: dictionary lookup, StarDict and WordNet (2026-12-02)

- Core (`src/core/dict.*`): reads StarDict dictionaries (`.ifo`, `.idx`, `.dict` or dictzip `.dict.dz`, optional `.syn`), including `sametypesequence` and per-entry type markers, text and HTML-ish entries. Lookup is case-insensitive (binary search over the sorted index, with a fallback for an unsorted one) and tries the word as given, lower case, without a possessive, then simple inflection stems (-s, -es, -ies, -ed, -ing, -er, -est, -ly). A damaged or unreadable dictionary is skipped rather than failing the lookup. Dictionaries are opened lazily on the first Define.
- Search folders: `$XDG_DATA_HOME/pagewren/dictionaries` (default `~/.local/share/pagewren/dictionaries`), the same under each `$XDG_DATA_DIRS` entry, the `stardict/dic` equivalents and `~/.stardict/dic`. `PAGEWREN_DICT_PATH` (colon separated) replaces the list. `er-define word` looks a word up from the command line.
- UI: "Define" in the selection popover and Ctrl+D open a dialog with results grouped by dictionary. With no dictionary installed it says where to put one; with no match it says so.
- WordNet 3.0: `data/wordnet/make-stardict.py` converts the Princeton database (not stored in the repository) to StarDict, with 147,306 entries and 4,063 irregular forms ("mice", "went") as synonyms; the result is about 11 MB. The Princeton licence is installed beside it. `-DPAGEWREN_WORDNET_DIR=<WordNet-3.0/dict>` builds and installs it. The RPM spec builds it as the separate `pagewren-wordnet` subpackage (licence "WordNet"), and the RPM workflow downloads the tarball and the spec checks its sha256.
- Tests: `ctest` `dict` builds plain, dictzip, unsorted, multi-field, HTML and corrupt fixtures. The built RPMs (main and wordnet) were produced locally and their file lists checked; they were not installed. The Define dialog was viewed in the real window with WordNet and with no dictionary.

Limits:

- DEB packaging has no WordNet yet (not built or tested here); on Debian and Ubuntu, convert it by hand per `data/wordnet/README.md`.
- The CI workflow change (download step) has not run on GitHub.
- Stemming is simple: some inflections are not found (WordNet's irregular forms are covered through synonyms; other dictionaries rely on the simple rules).
- The first WordNet lookup takes about 50 ms, later ones under 1 ms; the dictionary adds roughly 4 to 7 MB of memory once used, not measured against the memory target.
- Only StarDict is supported (no dictd, MDict or online lookup). Entries with images or audio resources show text only.

## 24. Two pages by default, narrower threshold, first page on the right (2026-12-04)

- The "Pages" preference defaults to "Two pages" (existing users keep the value they saved). The "Two pages" minimum page-area width drops from 1000 to 800 logical px, so the default 900 px window shows a spread. Automatic still needs 1400.
- A spread opens with a blank left page so the first page sits on the right and later spreads pair as 2-3, 4-5. The engine injects it with a `body::before` page break in the stylesheet whenever `spread` is set, so selection, hit testing and bookmarks keep working on ordinary pages. The engine counts the blank page; the UI subtracts it from the page label, bookmark list, notes list and bookmark snippets.
- Limits: in a spread the engine's page count is one higher than the number shown. The blank page is not drawn with a cover or border. Not yet seen in the real window (checked with `er-dump` and `er-check` on the Pride and Prejudice AZW3). The two EPUBs in `test-books/` are 913-byte outage pages, not real books.

## 25. Spread-wide images and a hidden library (2026-12-04)

- Engine: in a spread, an image at least 900 x 400 px and at least 1.3 times as wide as high takes a whole spread and is drawn across both pages, fitted inside the margins. On the first spread layout the engine finds these images once and inserts two `erfill` elements around each (a name no book uses, so saved positions keep their paths): "post" is the blank right page, and "pre" is switched on when the image would land on a right page. The pages between wide images do not depend on the fillers, so one layout without the "pre" fillers gives each image's page and a second layout with them settles it. A book with no wide image pays nothing; one with wide images gets up to two extra layouts per re-flow. One page mode shows the images as before, scaled to the column.
- Tested on a generated EPUB (two 1600 x 800 and 1800 x 700 PNGs, one small PNG) at 8 window sizes and fonts: exactly two wide spreads each time, drawn across the gutter. The test book is in the scratch directory, not in the repo; `test-books/` has no illustrated book.
- Limits: SVG images are still not drawn (LunaSVG is off). A caption after a wide image starts on the next spread. The image decode used to measure sizes at the first spread layout was not timed on an image-heavy book. A wide image that sits inside a text run (not in its own block) is pulled out onto its own spread. Selection and highlights do nothing on a wide-image spread.
- UI: the library window is hidden while a book is open and shown again when the last reader closes. It was hidden only if it was showing; `pagewren book.epub` (read in place) leaves it alone. With the library hidden, another book can only be opened from a file manager or the command line until the reader closes.

## 26. SVG images and self-update (2026-12-04)

- SVG: crengine draws SVG images (`<img src="a.svg">`) through NanoSVG, two header files vendored in `third_party/nanosvg` (zlib licence), so there is no new runtime or build dependency. LunaSVG stays off: crengine needs a patched fork of it, not the distribution's package. Checked on a generated EPUB (circle, rect and path rendered correctly). NanoSVG ignores `<image>` elements, so an SVG that only wraps a JPEG (a common cover page) still draws nothing. No text or CSS in SVG.
- Update check: the library window asks `https://api.github.com/repos/wyn-cmd/Pagewren/releases/latest` with the system `curl` (https only) at most once a day, when the "Check for updates" preference is on (default). A newer release shows a banner with an Update button. Preferences has a "Check now" row. Nothing about the user or the books is sent. The running version now comes from `project(VERSION)` in CMake (`version.cpp` had still said 0.6.1).
- Install, on a click of Update: the file is downloaded into `~/.cache/pagewren/updates`, checked against the release's `<file>.sha256`, then (AppImage) copied beside the running AppImage and renamed over it, or (.deb or .rpm under `/usr`, not `/usr/local`) installed with `pkexec apt-get|dnf|zypper|rpm`, which shows polkit's password dialog. A "Restart" button then starts the new version after this process exits. Without `pkexec` the package stays in the cache and the install command is shown. Any other install (build tree, `/usr/local`, no checksum file, not x86_64) opens the release page.
- The three release workflows now attach a `.sha256` file for every asset. A release without them is never installed automatically.
- Tests: `er-update-test` (ctest) covers version comparison, release JSON (draft, pre-release, foreign page, foreign or oddly named assets), the plan for AppImage, deb, rpm and unsupported hosts, the install command quoting, `sha256` against known vectors and `expectedHash`. Run against the live API: 0.6.2 reports up to date, and 0.1.0 sees 0.6.2 as newer with the real asset names. The updater's curl flags downloaded the 0.6.2 deb through GitHub's redirect and `fileSha256` matched `sha256sum` on it. The app starts with the banner and stored its check time.
- Not tested: a real update. No release newer than 0.6.2 exists, and 0.6.2 has no `.sha256` files, so the download, pkexec install, AppImage swap and restart code has only been compiled and read, not run. The first release that can update itself is 0.7.0; it can update to the one after that. The checksum comes from the same release as the file, so it catches a damaged download, not a tampered release; nothing is signed. The new workflow step has not run on GitHub.

## 23. Release 0.6.0 (2026-12-02)

Version bumped to 0.6.0 for the v2 work in sections 20 to 22: two-page spread, highlights and notes, and dictionary lookup. The release build compiles and `ctest` passes (store and dict). The RPM gains a `pagewren-wordnet` subpackage, and 128 and 256 px PNG icons are installed beside the SVG. The DEB does not include WordNet yet.

## 27. Release 0.7.1 (2026-12-04)

- A two-page spread no longer slides both pages on a flip turn. The right-hand page turns about the spine with perspective and a shadow: going forward the leaf shows the right half of the current spread, then the mirrored left half of the next one; going back plays the same turn in reverse. One-page flip turns and the crossfade fallback on slow frames are unchanged.
- The "Two pages" minimum page-area width drops from 800 to 600 logical px, and "Automatic" from 1400 to 800. The reader window opens at 600 x 700, so the default "Two pages" setting shows a spread without resizing the window.
- The accent colour (selection, active controls, focus rings, suggested-action buttons) is coral orange instead of libadwaita's blue, with white text: #D9532F in the light style and #E9663F in the dark style. It follows a change of the system style alongside the page theme.

Limit: the spread flip and the accent colour have not been viewed in the real window. They were compiled and run, and the build and all four `ctest` tests pass.

## 28. Release 0.7.2 (2026-12-05)

- Ctrl+F in the reader opens a find bar. Matches are painted as the text is typed; Enter and Shift+Enter, or the arrows, step through them and wrap round the book. Search folds case and spaces, ignores apostrophe differences, and matches across inline markup. A search with no match reads the rest of the book.
- "Edit range" in a highlight's popover shows its range with a handle at each end. Dragging a handle to a word moves that end while the other stays put. Enter or Save writes the new range, text and chapter to the store and keeps the colour and note; Escape or Cancel discards the edit.
- Ctrl+F in the library opens a search bar that narrows the grid by words in the title or author. Enter moves to the first match; clearing the bar shows every book again.
- Version bumped to 0.7.2 across CMake, packaging, AppStream and README.

Limit: the find bar, the edit handles and the library search were compiled and run but not viewed in the real window. All five `ctest` tests pass.

## 29. Release 0.7.3 (2026-12-05)

- The library search bar has a status filter (all books, new, in progress, finished) and a sort order (recently read, title, author, date added, progress) beside the text entry. Both apply on top of the search. "In progress" and "finished" split at 99.5% read, the same threshold as the card's status label. Closing the search bar clears the text and the status filter but keeps the sort order.
- The page indicator in the reader is a button. Clicking it, or pressing Ctrl+J, opens a box that takes a page number as shown in the header or a percentage of the book. Out-of-range numbers go to the nearest end. While the box is open it takes the keyboard and the controls do not hide.
- Version bumped to 0.7.3 across CMake, packaging, AppStream and README.

Limit: the new drop-downs and the jump box were compiled; all five `ctest` tests pass. They have not been viewed in the real window.

## 30. Release 0.8.0 (2026-12-05)

- A "Hyphenate text" switch in preferences writes the setting to the store. The engine loads crengine's per-language dictionaries from `hyph/` beside the stylesheet and forces `hyphens: auto` or `none`, so the book's own CSS cannot override it. When the dictionaries are missing hyphenation stays off and a warning is printed.
- The library has a "Continue reading" row above the grid for books that have been started and not finished, in the store's order. Each card shows the cover (or the title), the title and a progress bar; clicking a card opens the book. The row is hidden while a search or status filter narrows the grid.
- Version bumped to 0.8.0 across CMake, packaging, AppStream and README.

Limit: the switch and the row were compiled; all five `ctest` tests pass. They have not been viewed in the real window.

## 31. Release 0.9.0: links, highlight export, series and fullscreen (2026-12-10)

- Links: a click on a link in the text is handled before the page-turn zones. `Engine::linkAt` reads the `<a>` under a point. crengine rewrites links between a book's files to `#<file>_ <id>`, so every internal link is an id lookup; a relative link it could not place is ignored. A link whose text is a short marker (no two letters in a row: "1", "[2]", "*") and whose destination holds at most 1500 characters shows that text in a popover over the page, with a "Go to note" button. Any other internal link jumps. A jump pushes the old position on a stack of 50; a Back button in the header (shown while the stack is not empty) and Alt+Left pop it. External links open only for http, https and mailto, and only after a confirmation dialog that shows the address.
- Export: the Notes tab has "Copy all" and "Save as…". Both write Markdown from `src/core/export.*`: the title, the author and the counts, then each highlight as a block quote under its chapter heading, with its note after it. Items are in book order. The file name is made from the title.
- Series and details: schema version 7 adds `series`, `series_index` and `series_checked` to `library`. Import reads the series through crengine: Calibre's `calibre:series` and `calibre:series_index`, or, when those are absent in an EPUB 3 book, `belongs-to-collection` and its `group-position`. The number is read as a decimal, so "1.5" is kept (crengine's own accessor truncates it to an int). A book imported earlier has `series_checked = 0` and takes its series from the book the first time it is opened in a reader (`fillLibrarySeries`). The library card shows "Series #n", search matches the series, and there is a "Series" sort (series name, then number, books with none last). "Edit Details…" in the card menu changes title, author, series and number in the library only; the book file is not touched, and the reader still shows the book's own title.
- Fullscreen: F11 or a header button.
- Tests: `ctest` has three new checks. `er-export-test` covers the Markdown and file names. `store` covers the series columns, editing and the one-time fill. `links` (`er-links-test`) runs on a book built from `src/tools/fixtures/links-epub` and checks a footnote link, two jump links, an external link and an unresolvable link. `series.*` (`er-series-test`) checks the series name and number, through both the engine and `readInfo`, for a Calibre book, an EPUB 3 collection with a decimal position, a collection with no position, and a book with none. All fifteen `ctest` entries pass.

Limits:

- Not viewed in the real window: the footnote popover, the Back button, the confirmation dialog, the export buttons and file dialog, the details dialog and the series label. The app starts and opens the fixture book without errors, but no click was made.
- There is no pointer cursor over a link, because a hit test on every pointer move would wake the engine while reading. A link is found only on a click.
- Back returns to the top of the page the link was on, not to the exact line.
- A link whose destination is a note longer than 1500 characters, or whose text is a word, jumps instead of showing a popover. A noteref with a long label is therefore not recognised.
- A highlight spanning a wide-image spread, and links on one, are not handled (selection is already off there).
- Edited details are lost if the book is removed and added again. A collection of type "set" is shown as a series, because crengine does not tell them apart, and only the first `belongs-to-collection` is used.
- The fullscreen change re-flows the book (the page size changes).

## 32. Unreleased: fractional scaling and header timer (2026-12-23)

- Pages render at the window's exact scale (`gdk_surface_get_scale`, GTK 4.12 or later; older GTK keeps the whole-number scale). At 125 percent a page has 39 percent of the pixels it had before, when it was drawn at 200 percent and scaled down. The page widget places the texture on whole device pixels, so text is not resampled. A scale change with the window open re-flows the book.
- The header no longer re-arms its hide timer every 3 seconds while the pointer rests on it. The pointer leaving the header arms it.
- Checked in a headless mutter at 100 and 125 percent: texture size equals device size, the page origin is on a whole pixel, and no timer is armed while hovering.

Limit: text sharpness, selection and highlight handles at a fractional scale have not been viewed in the real window.

## 33. 0.9.4: memory use and two crashes (2026-12-25)

- crengine draws straight into the page image, so an open book no longer keeps a second width x height x 4 byte buffer. Rendered pages were pixel-identical to before in the combinations compared (text, comic and wide-image books, one page and spread, light and dark).
- Closing a book never waits for the crengine lock. Its document is queued and freed by whoever can take the lock, followed by `malloc_trim` on glibc.
- Fixed a segfault when two threads used crengine at once: an `Engine` was destroyed without the lock.
- At most 12 books can be open. crengine has 16 document slots and parsing borrows several; in testing, 13 books held open crashed while others were imported and loaded. Further books are still added to the library, and one message says why they did not open.

Limit: the message and closing a window have not been tried in the real window.

## 34. 0.9.5 lighter import, less memory after layout, new icon (2026-12-28)

- Adding a book reads only its package file and cover, not its chapters (`loadMetadata` in `src/engine/engine.cpp`). A metadata-only load does not notice an empty spine, so `hasSpine` checks for one. Anything else unexpected falls back to opening the book in full. This also shortens the time an import holds the crengine lock, which a page turn in an open book has to wait for.
- Checked on 87 distinct books and 12 malformed files, giving the same accept or reject, title, author, series and cover pixels as before. Reading all 99 took 3.1 s instead of 5.6 s, and the slowest (a 4,792-page omnibus) went from 565 to 48 ms.
- Freed heap goes back to the system after every whole-book layout, not only when a book closes. In the engine alone, memory after a theme and a text-size change fell from 28.8 to 19.6 MB (610 pages) and from 49.4 to 42.3 MB (4,792 pages). Opening a small book saves about 1 MB or less.
- The app icon is an open book with a turning page, on a brown tile.
- Measured and left alone because a page renders in about 1.5 to 3 ms (11 ms for a comic) and a typical book opens in 100 to 275 ms, so an on-disk layout cache would only help very large books.
- New test `info` (`er-info-test`).

Limit is that a colour-only theme change still lays the whole book out again (about 150 ms for 610 pages, 1.1 s for 4,792).

## 35. 0.9.6 Cuttlefish edition, borderless comics, adaptive gradients (2026-12-28)

- Added the `PAGEWREN_FRONTEND` CMake option accepting `GTK4`, `Cuttlefish`, or `Both` so the GTK4/libadwaita frontend (`src/ui/`, binary `pagewren`) and the native CutefishToolkit frontend (`src/ui_cuttlefish/`, binary `pagewren-cuttlefish`) build separately while sharing `er_core` and `er_engine`.
- Added `src/ui_cuttlefish/` with library grid, Continue Reading, search/filter/sort, drag-and-drop and portal file import, edit details, reader window with collapsible Contents/Bookmarks/Notes sidebar, Markdown highlight export, find bar, jump-to-page, highlight notes, dictionary lookup, footnotes, per-book theme and text size, fullscreen, preferences, reading statistics charts, and update checks.
- Added `Engine::isImageOnly()` so comics and image-only books render with zero engine margins while regular text books keep their default margins and subtle page border.
- Added uniform aspect-preserving best-fit scaling for full-size comic pages and adaptive background matching that trims solid engine padding (top, bottom, sides, and center spread gutter) and paints smooth linear gradients when opposite comic edges differ in colour.
- Added a cover fallback in `Engine::readInfo()` so image-only books and CBZ archives always generate thumbnails, background cover backfill in the Cuttlefish library, and filename-stem fallback when metadata titles match the content hash.
- Added `Ctrl+O` in both library and reader windows to open or import books.
- Replaced per-pixel `memcpy` loops with direct row `uint32_t` copies and skipped unnecessary sidebar rebuilds during layout updates.

## 36. 0.9.6.2 edition-aware updater (2026-12-28)

- Added `er::update::Edition` (`Gtk4`, `Cuttlefish`), `editionName()`, and `detectEdition()` so each installed edition identifies itself from the running executable path (`pagewren-cuttlefish` vs `pagewren`).
- Updated `er::update::plan()` to match edition-specific release assets (`pagewren-*` / `Pagewren-*` for GTK4 and `pagewren-cuttlefish-*` / `Pagewren-Cuttlefish-*` for Cuttlefish) and return `Plan::Page` when the matching edition's asset is absent so installs never cross-update between editions.
- Added unit tests covering edition detection, package selection, and fallback behavior in `src/core/update_test.cpp`.
- Updated GitHub Pages to dynamically fetch the latest release assets for both GTK4 and Cuttlefish editions.
