# ur-reader

A focused desktop manga reader for CBZ / CBR / CB7 / CBT archives.

Most comic readers try to be too many things at once, or ship a pile of
toggles while getting the defaults and interactions wrong. ur-reader does one
thing well: **read a comic archive with the right combination of page
progression and view options.** Library/catalog management is deliberately
out of scope — the reader is a standalone tool that a separate library app can
drive (see [DESIGN.md](DESIGN.md)).

## Features

- **Formats** — CBZ (Zip), CBR (RAR4/RAR5), CB7 (7z), and CBT (Tar), via
  `libarchive`; format is detected by content, not extension
- **Paged reading** — single page and double-page spreads, with automatic
  wide-spread detection and per-page overrides
- **Continuous scroll** — vertical webtoon-style reading
- **Reading direction** — RTL (manga) and LTR, with strict 2-zone navigation
- **Fit modes** — width, height, whole-page, original, and smart, cycleable
  in-app
- **Zoom & pan** — Ctrl+wheel or `+`/`-`/`0` in paged mode; drag pans while
  zoomed in (per-session, never persisted)
- **Threaded decode** — background image decoding with a memory-budgeted
  LRU cache and prefetch; failed pages render an explanatory placeholder
  instead of a silent blank. Decoded pages outside the reading window are
  released, so memory tracks the budget rather than the number of pages read
- **Hostile-archive handling** — every entry read is capped, declared sizes in
  archive headers are never trusted as allocation sizes, image dimensions are
  checked before decode, and a damaged archive opens on the pages that
  survived instead of refusing the whole file
- **Scrubber thumbnail preview** — hovering or dragging the page slider pops
  a small preview of the page under the cursor
- **Resume support** — per-book progress (page, view settings, spread
  overrides) persisted to an atomic JSON file, keyed by a partial-hash book id
- **ComicInfo.xml hints** — `<Manga>` value sets reading direction; per-page
  `DoublePage="true"` becomes a spread override (both lower-priority than the
  user's saved choices); `<Title>`/`<Series>`/`<Volume>` feed `--probe`
  metadata
- **Scriptable** — CLI launch arguments in, progress file out; no library
  required

## Building

Requires a C++20 compiler, CMake ≥ 3.21, Qt 6, and libarchive.

```sh
# Debian/Ubuntu dependencies
sudo apt install qt6-base-dev libarchive-dev cmake g++

cmake -S . -B build
cmake --build build
```

This produces the `build/ur-reader` executable plus per-module smoke tests.

## Usage

```sh
ur-reader <archive> [--page N] [--mode paged|scroll]
                    [--direction rtl|ltr] [--session-id ID]
ur-reader --help | --version
```

`--session-id` is accepted for launcher compatibility and then ignored: the
progress file records no per-launch identity, so there is nothing for it to
correlate with.

When an option is omitted, the reader falls back through: CLI argument →
saved progress → auto-detection → configured default.

Two non-interactive subcommands let a catalog app (e.g. ur-library) index a
collection without opening a window:

```sh
ur-reader --probe <archive>                          # metadata JSON to stdout
ur-reader --cover <archive> --out cover.png [--max 512]  # downscaled cover
```

### Controls

| Input | Action |
|---|---|
| Click left / right half | Previous / next (mapped to reading order — flips for RTL) |
| Drag | Pan while zoomed (paged); scroll continuously (scroll mode) |
| `Space` / `PageDown` | Next |
| `Backspace` / `PageUp` | Previous |
| `←` `→` | Page by physical direction |
| `↑` `↓` / wheel | Pan within a page (paged) / scroll (scroll mode) |
| `Home` / `End` | First / last page |
| `G` | Go to page… |
| `M` / mode button | Toggle paged ↔ scroll |
| `D` | Toggle double-page spreads |
| `R` | Toggle reading direction (RTL ↔ LTR) |
| `Z` | Cycle fit mode (smart → whole → width → height → 1:1); paged only |
| `O` | Cycle the current page's spread override (auto → pair → single) |
| `T` | Toggle auto-trim of uniform page borders |
| `S` | Toggle snap-to-page-boundary (scroll mode) |
| Ctrl+wheel, `+` `-` `0` | Zoom in / out / reset (paged) |
| `F` | Toggle fullscreen (`Esc` or right-click to exit) |
| `F1` or `?` | Show the keyboard & mouse list |
| Scrubber | Click or drag to jump to any page |

Press `F1` (or `?`) in-app for this list. The right-click context menu carries
everything except zoom — including a **View options** submenu for auto-trim,
snap, cover-alone, pair-offset and background colour — and shows each entry's
key, so the menu and the keybindings cannot drift apart. In fullscreen the
chrome auto-hides and reveals on mouse movement (and stays up while you are
dragging the scrubber). Advancing past the last page shows an end-of-book
notice.

Global settings that have no in-app control — cache budget, prefetch window,
default mode — live in `$XDG_CONFIG_HOME/ur-reader/config.json`, which is
written with its defaults on first run.

## Project layout

The reader is built as seven modules in a one-way dependency chain —
`core → archive → model → decode → view`, with `session` and `app` on top.
The `archive` and `model` modules link no GUI code and are unit-testable in
isolation.

```
src/
  core/      shared types and utilities
  archive/   libarchive wrapper
  model/     page list, spread & reading-mode detection
  decode/    threaded decode + LRU cache
  view/      QGraphicsView reading widgets (paged + scroll)
  session/   book identity, progress file, global config
  app/       CLI, mode resolution, chrome, main window
tests/       one smoke test per module, plus util/CLI logic checks and a
             hostile-archive regression suite
```

Each module has a smoke test under `tests/`, plus a `security_smoketest` that
generates hostile archives (lying headers, duplicate entry names, truncated
files, oversized metadata) into a temp directory and checks the reader refuses
them cleanly. They are registered with CTest, which supplies the offscreen
platform and a scratch `HOME`/`XDG_*` so a test run never touches your real
progress files:

```sh
ctest --test-dir build --output-on-failure
```

Individual tests can still be run by hand:

```sh
./build/archive_smoketest test_data/sample.cbz
QT_QPA_PLATFORM=offscreen ./build/view_smoketest test_data/sample.cbz
# ... and so on for model / cache / decode / session / app / security
```

## Design

See [DESIGN.md](DESIGN.md) for the full design rationale — the reader/library
decoupling contract, the progress-file schema, navigation and view-option
decisions, and known v1 simplifications.

## License

[MIT](LICENSE).
