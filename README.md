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
  instead of a silent blank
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
| `Space` / `PageDown` | Next |
| `Backspace` / `PageUp` | Previous |
| `←` `→` | Page by physical direction |
| `Home` / `End` | First / last page |
| `G` | Go to page… |
| `M` / mode button | Toggle paged ↔ scroll |
| `D` | Toggle double-page spreads |
| `R` | Toggle reading direction (RTL ↔ LTR) |
| `Z` | Cycle fit mode (smart → whole → width → height → 1:1) |
| `O` | Cycle the current page's spread override (auto → pair → single) |
| Ctrl+wheel, `+` `-` `0` | Zoom in / out / reset (paged; drag pans while zoomed) |
| `F` | Toggle fullscreen (`Esc` or right-click to exit) |
| Scrubber | Click or drag to jump to any page |

Everything above is also reachable from the right-click context menu. In
fullscreen the chrome auto-hides and reveals on mouse movement. Advancing
past the last page shows an end-of-book notice.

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
tests/       one smoke test per module, plus util/CLI logic checks
```

Each module has a smoke test under `tests/`; the GUI tests run headless via
Qt's offscreen platform:

```sh
./build/archive_smoketest test_data/sample.cbz
./build/view_smoketest    test_data/sample.cbz
# ... and so on for model / cache / decode / session / app
```

## Design

See [DESIGN.md](DESIGN.md) for the full design rationale — the reader/library
decoupling contract, the progress-file schema, navigation and view-option
decisions, and known v1 simplifications.

## License

[MIT](LICENSE).
