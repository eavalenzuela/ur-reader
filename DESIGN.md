# ur-reader — Design Document

A focused desktop manga reader for CBR/CBZ (and CB7/CBT) archives.

## Philosophy

Most manga readers try to be too many things at once, or ship a pile of
toggles while getting the *defaults and interactions* wrong. ur-reader does
one thing well: **read a comic archive with the right combination of page
progression and view options.**

The library/catalog concern is deliberately **out of scope** for the reader
itself. The reader is a standalone executable. A separate library app (built
later, independently) launches the reader and consumes the progress it writes.

## Scope

**In scope (v1)**
- Open CBZ (Zip), CBR (RAR4 / RAR5), CB7 (7z), and CBT (Tar) archives.
- Paged reading: single page and double-page spread.
- Continuous vertical scroll (webtoon) reading.
- RTL and LTR reading direction.
- Auto-detection of reading mode; CLI override; in-app toggle.
- Spread (double-page art) detection with manual per-page override.
- Essential + high-value view options (see below).
- Resume support via a per-book progress file.
- CLI args so an external library app can drive it.

**Out of scope (v1)**
- Library / catalog / metadata browser (separate app).
- Page rotation, color adjustment, configurable downscale filter.
- Network features, online sources, downloading.

---

## Architecture

### Decoupling: reader vs library

The reader is one process and **never knows the library exists**. The contract
between them is two one-directional channels:

1. **Library → Reader**: command-line arguments at launch.
2. **Reader → Library**: a per-book *progress file* the reader writes
   continuously (debounced). The library reads it whenever it wants.

Ownership rule:

- The **reader** owns *"where am I in this book, and how am I viewing it."*
- The **library** owns *"what books exist and how they relate."*

No overlap. Because the reader writes its own progress file, it also has
resume support when run completely standalone — the library is just an
optional consumer of the same files.

### Modules

Each module is independently testable. The archive layer and book model do
not link Qt GUI.

1. **Archive layer** — open archive, list entries, extract entry to memory by
   index. Pure C++, no Qt GUI. Backed by `libarchive` (one read-only
   dependency; v1 uses Zip + RAR, the same API later covers 7z/Tar). Detects
   and stashes `ComicInfo.xml` without parsing it.
2. **Book model** — natural-sorted ordered page list, aspect-ratio cache,
   spread flags, metadata. No Qt GUI.
3. **Decode/cache service** — async image decode on a thread pool; prefetch
   ±N pages; explicit LRU bitmap cache with a memory budget.
4. **View widgets** — `PagedView` and `ScrollView`, both fed by the same Book
   model.
5. **Session/progress** — load and save the per-book progress file.
6. **App shell** — argument parsing, mode resolution, window chrome, the
   mode toggle, keybindings, fullscreen handling.

### Technology

- **Language/UI**: C++ / Qt.
- **Archives**: `libarchive` — single dependency. Reads cbz (Zip), cbr
  (RAR4/RAR5; RAR5 read support since libarchive 3.2.0), cb7 (7z), and cbt
  (Tar). Format is detected from file content, not the extension.
- **Paged rendering**: `QGraphicsView` + `QGraphicsScene` — smooth zoom/pan,
  fit modes, and double-page layout (two `QGraphicsPixmapItem`s).
- **Scroll rendering**: a tall `QGraphicsScene` with one item per page (one
  toolkit, see "Resolved decisions"). Recycling is done on the *pixmaps*, not
  the items: an item's geometry is permanent — it is what the layout is made
  of — but its image is released once the reader scrolls away from it, so
  memory follows the reading window rather than the number of pages visited.
- **Decode pipeline**: `QImageReader` on a `QThreadPool`; custom LRU cache
  (not `QPixmapCache` — we want explicit memory control).
- **Page ordering**: natural sort of archive entry names. Never trust the
  archive's stored order.
- **RTL**: handled in *our* page-index logic and click-zone logic. Qt's
  `layoutDirection` is used only for chrome widgets, never for page flow.

---

## Reading modes

Two first-class modes: **paged** and **scroll**. Mode is resolved by this
precedence:

```
1. CLI --mode argument            (highest priority)
2. saved progress file (per-book remembered mode)
3. auto-detection
4. global default from config     (fallback)
```

The in-app **top-right toggle** overrides the current session and writes the
new mode into the progress file, so it becomes the remembered default. The
toggle is just "user-supplied detection result" — one code path.

### Auto-detection

At startup the reader reads the *headers* of ~20 pages stratified across the
book — a 64 KB prefix of each entry, never a full decompression, so this stays
cheap enough to run on every open. It is not only mode detection that wants
these numbers: spread grouping and the decoder's memory budget both need to
know what a page of this book costs before one has been decoded.

- Most pages very tall (height/width ≳ 2.5), often uniform width → **scroll**.
- Normal page ratio (height/width ≈ 1.4) → **paged**.

### Spread detection (separate from mode)

Within a paged book, any landscape page (width > height) is flagged as a
standalone double-page spread, so double-page mode does not mispair it with a
normal portrait page. The user can override per page (force-single /
force-pair); overrides persist in the progress file.

Page sizes are learned lazily — sampled at startup, filled in as pages decode
— so the grouping is provisional. When a page turns out to be wide after the
units were built, the view re-pairs and returns the reader to the page they
asked for, rather than leaving them one page off for the rest of the session.

---

## Navigation

### Paged mode

- **Click zones**: strict 2-zone — left half / right half. Every pixel of the
  page area pages; a press only counts as a page turn if the pointer has not
  moved past the drag threshold by the time it is released, so paging keeps
  working while zoomed in (where a drag pans instead). Zones map to **reading
  order**, not screen sides: in RTL the left zone is "next." Zones flip
  automatically with reading direction, including when the user toggles
  direction mid-book.
- **Keyboard**:
  - `Space` / `PageDown` = **next**, always (reading-order, never flips).
  - `←` / `→` = **physical** direction (left arrow always moves left visually;
    in RTL that means `←` = next).
  - `Home` / `End` = first / last page.
  - `G` = go to page.
  - `F` = toggle fullscreen. `Esc` = exit fullscreen.
  - `D` = toggle double-page. `M` = toggle reading mode.
  - `R` = toggle reading direction. `Z` = cycle fit mode.
  - `O` = cycle the current page's spread override (auto → pair → single).
  - `T` = toggle auto-trim. `S` = toggle scroll-mode snap.
  - `F1` / `?` = the keyboard & mouse list. Every window-level key is a real
    `QAction`, so the right-click menu renders its shortcut and the two cannot
    describe different bindings.
  - `↑` / `↓` / wheel = pan within a page that is taller than the viewport.
    Fitted pages anchor to the edge you are reading towards (top going
    forward, bottom going back) instead of landing mid-page.
  - `+` / `-` / `0` = zoom in / out / reset (paged mode; Ctrl+wheel zooms
    around the cursor, and left-drag pans while zoomed in).
- **Scrubber**: a page slider in the chrome; runs right-to-left in RTL so
  dragging matches page flow. A thumbnail preview pops above the cursor on
  hover and during drag, fed by an independent `ThumbnailService` (small LRU
  cache, single-threaded so it never starves the main decoder).
- **End-of-book**: "next" past the last page shows a subtle end-of-book
  affordance rather than silently doing nothing. (Future hook: the library can
  use this for "next chapter.")

### Scroll mode

Kept consistent with paged — same mental model, no third zone anywhere.

- Wheel / trackpad / drag = continuous scroll (primary input). A left press
  becomes a page jump only if it is released without moving; anything further
  is a drag. The vertical scrollbar is shown as needed, as the position cue.
- Left/right click zones page up/down (~90% of viewport, with overlap).
- `Space` = jump ~90% of viewport height.
- **Free-scroll by default**; per-book toggle to **snap** to page boundaries.

---

## Chrome (menus & navigation UI)

- **Windowed mode**: chrome (scrubber, view-option controls, mode toggle) is
  **normally visible** — persistent, not auto-hiding.
- **Fullscreen mode**: chrome **auto-hides**. It auto-reveals on mouse
  movement and auto-hides again after ~2s idle.
- **Exiting fullscreen**: `Esc` key or the **right-click context menu**.
- Right-click anywhere opens a context menu (view options, exit fullscreen,
  go-to-page). Right-click is otherwise unused, so it is free real estate.
- When chrome is visible, clicks on chrome widgets do not fall through to
  paging — only clicks on the bare page area page.

---

## View options

Scope for v1: **essential + high-value**. Rotation, filter quality, and color
adjustment are deferred.

| Option                              | Scope        | Notes                                         |
|-------------------------------------|--------------|-----------------------------------------------|
| Fit: width / height / whole / 1:1 / smart | per-book | smart = whole-page, but fit-width for tall pages; paged mode only — scroll always fits width |
| Background color                    | global       | black / dark gray / white swatches in the context menu; default dark gray |
| Double-page on/off                  | per-book     | with cover-alone offset (first page unpaired) |
| Pair-offset nudge                   | per-book     | shift pairing to fix misaligned spreads       |
| Spread override (force single/pair) | per-book, per-page | persisted in progress file              |
| Zoom & pan                          | per-session  | resets on book open                           |
| Auto-trim borders                   | per-book     | crop uniform whitespace from badly scanned pages |
| Page gap                            | global       | spacing in spreads and in scroll; config file only |

Everything in this table except page gap has a control in the right-click
menu's **View options** submenu (and, where a key exists, a keybinding). The
global config file is written with its defaults on first run so the remaining
settings are discoverable as a file rather than by reading the source.

### Persistence split

- **Global config file**: background color, page gap, global default mode,
  prefetch/cache budget.
- **Per-book progress file**: current page, reading mode, reading direction,
  fit mode, double-page on/off, pair-offset, per-page spread overrides,
  auto-trim on/off, snap on/off.
- **Not persisted**: zoom/pan (per-session; reset on book open).

---

## Reader ↔ Library contract

### Launch (Library → Reader)

```
ur-reader <archive-path> [--page N] [--mode paged|scroll]
          [--direction rtl|ltr] [--session-id <uuid>]
```

- `<archive-path>` — required.
- `--page` / `--mode` / `--direction` — optional overrides. When absent, the
  reader falls back through the resolution precedence above.
- `--session-id` — **accepted and ignored.** The progress schema has no
  session field, so there is nothing on the reader side to correlate a launch
  with. It stays in the grammar only so a launcher that always passes one is
  not rejected. (ur-library's DESIGN.md still describes this as associating a
  launch with progress writes; that claim needs the matching correction.)

### Catalog probe (Library → Reader)

Two non-interactive subcommands let a library build its catalog without opening
a window, and without itself understanding any archive format. Both run
windowless and exit; diagnostics go to stderr, so stdout / the output file is
clean. Exit codes match the launch path: `0` ok, `1` archive unreadable / no
pages, `2` bad arguments.

```
ur-reader --probe <archive-path>
ur-reader --cover <archive-path> --out <png> [--max 512]
```

- `--probe` prints one JSON object to stdout:
  `{ "id", "title", "page_count", "kind": "comic", "series", "volume" }`.
  `id` is the same `p1:` partial hash used for the progress file; `series` /
  `volume` are a best-effort parse of the filename (explicit `v01` / `vol 3` /
  `#4` / trailing number), `null` when ambiguous — a hint the library may
  override, never authoritative metadata. When the archive carries a
  `ComicInfo.xml`, its `<Title>` / `<Series>` / `<Volume>` (or integral
  `<Number>`) take precedence over the filename heuristics — explicit
  metadata beats guessing, but both remain hints.
- `--cover` writes a downscaled PNG of the first page (longest edge `--max`,
  default 512; never upscaled) to `--out`.

`--probe` needs no GUI (`QCoreApplication`); `--cover` uses Qt's image plugins
(`QGuiApplication`). The subcommand is detected from argv before the
application object is constructed, so the normal Widgets launch path is
untouched.

### Progress file (Reader → Library)

- One file per book, in `QStandardPaths::AppDataLocation`
  (`~/.local/share/ur-reader/progress/<id>.json` on Linux). Glob-able by the
  library, individually deletable.
- Written by the reader, debounced (on page change, settle ~0.8s) **and only
  when something other than the clock changed** — a rewrite wakes anything
  watching the directory, so an idle reader must not generate them.
- **Atomic writes**: write to a temp file, then `rename()` over the real one,
  so the library never reads a half-written file.
- The reader is the **sole writer**; the library is **strictly read-only** —
  no merge problem.
- Standalone reader uses the same file for its own resume support.
- The file is pure persistent state — it carries **no live "currently
  reading" indicator** and nothing about whether a reader process is running.

#### Book identity

`book.id` is the file key. It is computed as:

```
"p1:" + hex( SHA-256( file_size_bytes ++ first_64KB ++ last_64KB ) )
```

The `p1:` prefix tags the partial-hash *algorithm version*, so a future
algorithm change cannot silently collide with old IDs. Partial hashing is
near-instant even on large (300 MB+) archives and survives the archive being
moved or renamed. `book.path` is stored for display and relaunch only — if the
archive moves, the path goes stale but progress is not lost.

#### Schema

```json
{
  "schema": 1,
  "book": {
    "id": "p1:9f2a4c...e4",
    "path": "/games/games/starsector/manga/One Piece v01.cbz",
    "page_count": 210,
    "title": "One Piece v01"
  },
  "progress": {
    "page": 47,
    "completed": false,
    "open_count": 5,
    "first_opened": "2026-05-16T10:00:00Z",
    "last_read": "2026-05-16T11:23:00Z"
  },
  "view": {
    "mode": "paged",
    "direction": "rtl",
    "fit": "smart",
    "double_page": true,
    "cover_alone": true,
    "pair_offset": 0,
    "auto_trim": false,
    "snap": false
  },
  "spread_overrides": { "12": "pair", "13": "single" }
}
```

#### Field reference

| Field | Type | Notes |
|---|---|---|
| `schema` | int | Schema version. Files claiming a *newer* schema are rejected rather than guessed at; there is no migration, because there is nothing yet to migrate from. |
| `book.id` | string | Partial-hash identity key (see above). |
| `book.path` | string | Last known absolute path; display/relaunch only. |
| `book.page_count` | int | Total pages in the archive. |
| `book.title` | string | Display title (derived from filename for now). |
| `progress.page` | int | **Absolute** page index — not a spread index. The view layer re-pairs for double-page mode on its own. |
| `progress.completed` | bool | Sticky: latched once the last page has been on screen — which in a double-page spread means the last page of the *unit*, not the page the position is recorded as. Never cleared by navigating back. |
| `progress.open_count` | int | Plain incrementer; +1 per reader launch of this book. |
| `progress.first_opened` | string | ISO-8601 UTC; set once. |
| `progress.last_read` | string | ISO-8601 UTC; updated on each save. |
| `view.mode` | enum | `paged` \| `scroll`. |
| `view.direction` | enum | `rtl` \| `ltr`. |
| `view.fit` | enum | `width` \| `height` \| `whole` \| `original` \| `smart`. |
| `view.double_page` | bool | Double-page spread on/off. |
| `view.cover_alone` | bool | First page unpaired in double-page mode. |
| `view.pair_offset` | int | Nudge applied to spread pairing. |
| `view.auto_trim` | bool | Crop uniform border whitespace. |
| `view.snap` | bool | Scroll-mode snap-to-page-boundary. |
| `spread_overrides` | object | Sparse map: page index (string key) → `single` \| `pair`. |

Consumer split: the library reads `book` + `progress` to render a shelf; it
never needs `view` or `spread_overrides`, which are reader-internal. Zoom/pan
is per-session and is deliberately **not** persisted.

---

## Source layout

Header skeletons exist under `src/`; `.cpp` implementations are pending. Each
top-level directory maps to one module from the Architecture section. Both
view widgets derive from a `QGraphicsView`-based `ReaderView` base — one
toolkit, shared zoom/pan and 2-zone click logic (no QML).

```
src/
  core/      natural_sort.h                  reader-internal utilities, no deps
             stratified_sample.h             (built as ur-util; shared enums
                                             moved to ../ur-core/core/types.h)
  archive/   comic_archive.h                 libarchive wrapper, no GUI
  model/     page.h book.h comic_info.h      page list, detection, ComicInfo
                                             parsing — no GUI
  decode/    decoded_image.h page_cache.h    async decode + LRU cache, with
             decode_service.h auto_trim.h    optional border auto-trim;
             thumbnail_service.h             secondary low-res decode path
  view/      reader_view.h                   QGraphicsView base
             paged_view.h scroll_view.h      the two reading widgets
  session/   app_config.h                    global config (book id + progress
                                             schema now live in ../ur-core)
  app/       cli_options.h mode_resolver.h   arg parsing, mode precedence,
             chrome_controller.h             chrome visibility policy,
             hover_scrubber.h                hover-aware slider widget,
             scrubber_preview.h              floating thumbnail popup,
             probe.h                         --probe/--cover subcommands,
             main_window.h main.cpp          top-level window + entry point
../ur-core/ core/types.h                     shared contract (own repo):
             session/book_identity.h          partial-hash book id +
             session/progress_file.h          progress JSON schema
CMakeLists.txt                               Qt6 Widgets + libarchive + ur-core
```

Dependency direction is one-way: `core` ← `archive` ← `model` ← `decode` ←
`view`, with `session` and `app` on top. `archive` and `model` never link Qt
GUI, so they stay unit-testable in isolation.

## v1 MVP definition

Open CBZ/CBR → natural-sort pages → paged (single + double) and vertical
scroll modes → RTL/LTR → fit modes → prefetch cache → essential + high-value
view options → write progress file → accept launch args.

No library, no metadata browser. A complete, genuinely useful tool on its own.

---

## Hostile and damaged archives

An archive is untrusted input from an untrusted source, and almost every
number in it is chosen by whoever built it. The reader therefore treats the
archive as a *proposal* about sizes, never as an instruction:

- **Every entry read is capped** (256 MB for a page, 4 MB for `ComicInfo.xml`).
  Nothing else bounds how far a member expands, and both the GUI decode path
  and the windowless `--probe` — which reads `ComicInfo.xml` — run that
  decompression. A 4 MB file whose metadata inflates to gigabytes must not be
  able to OOM a library scan.
- **Declared sizes never drive allocations.** `archive_entry_size` is a header
  field with nothing cross-checking it against the payload; it is used to
  *reject* an entry, and the read buffer is reserved against a small fixed
  ceiling instead. A member that reads short of its declared size is a failure,
  not a short success — half a JPEG decodes to half a page in silence.
- **Pages are identified by physical rank, never by name.** Archive members may
  share a name; a name-keyed lookup makes one page serve another's bytes and
  hides the other entirely, which is a content-substitution primitive as well
  as a bug.
- **Image dimensions are checked before decode** (80 MP), and the process
  states its own `QImageReader` allocation limit rather than inheriting Qt's
  default — that default is overridable by the environment the reader is
  launched from, which is not a decision the reader gets to delegate.
- **Metadata fields are bounded** (512 chars for `<Title>` / `<Series>`).
  `--probe` prints them to stdout, where a library parses them into its
  catalog and renders them: an unbounded field there is a memory cost in two
  processes and a display corruption in one.
- **Archiver droppings are not pages.** `__MACOSX/._page01.jpg` sidecars and
  dotfiles are regular files with image extensions that sort before real
  pages; unfiltered they double the reported page count and open the book on
  an undecodable stub.
- **A damaged archive opens on what survived.** Header enumeration that hits
  corruption keeps the entries gathered so far and flags the book as
  truncated, surfaced once through the flash overlay. An interrupted download
  should cost the tail of a chapter, not the chapter.

Decoded pages are budgeted twice over: the LRU cache bounds what has been
delivered, and an in-flight reservation bounds what the worker pool is
allowed to be decoding at once (half the cache budget). Without the second
half, a prefetch fan-out across every core holds several times the configured
budget in images the cache has never seen.

## ComicInfo.xml

The archive layer detects a `ComicInfo.xml` member and stashes its raw bytes
(`ComicArchive::hasComicInfo` / `comicInfoXml`). The model layer parses it
into `ComicInfoHints` (`Manga` value plus per-page `DoublePage` / `Type`)
on a best-effort basis — malformed metadata never blocks reading.

Hints feed into the reader's resolution chain at a **lower priority than CLI
or saved progress**:

- The `<Manga>` value gives a direction hint: `YesAndRightToLeft` → RTL,
  `No` → LTR. Plain `Yes` is ambiguous about direction (manhwa can be LTR)
  and is treated as no hint. Applied only when neither CLI nor saved
  progress sets a direction.
- Per-page `DoublePage="true"` becomes a `ForcePair` spread override on
  the corresponding `Book::Page`, applied only when the user has not
  already saved an override for that page.

`Type` (`FrontCover`, `Story`, `Advertisement`, ...) is captured in
`ComicInfoHints::pages` but currently has no behavior wired to it.

Book metadata — `<Title>`, `<Series>`, `<Volume>`, and `<Number>` (when it
parses as an integer) — is also captured and consumed by the `--probe`
subcommand, where it takes precedence over the filename heuristics.

## Resolved decisions

- **Archive formats**: CBZ, CBR, CB7, CBT — all via `libarchive`, all
  content-detected (extension is informational).
- **RAR coverage**: `libarchive` reads RAR4 and RAR5; no second archive
  library needed.
- **ComicInfo.xml**: parsed into structured hints, fed into direction and
  spread resolution at lower priority than CLI / saved progress (see above).

## Status

**v1 is implemented.** All seven modules are built and verified; each has a
smoke test under `tests/`, plus a hostile-archive suite
(`security_smoketest`). All of them are registered with CTest, which supplies
the offscreen platform and a scratch `HOME`/`XDG_*`:

```
cmake -S . -B build && cmake --build build     # needs Qt6 + libarchive
ctest --test-dir build --output-on-failure
```

`build/ur-reader <archive.cbz>` opens a working reader window.

Known simplifications that remain, all deliberate:

- No way to open a book from inside the app (no file dialog, no drag-and-drop,
  no recent files) and no "next volume" at end-of-book. The reader is launched
  with a path; the library owns what comes next.
- `ScrollView::currentPage()` and its layout pass are O(pages), as is
  `PagedView::unitIndexForPage`. Correct at any size, but a 100,000-page book
  will feel it.
- Archive entry names are never sanitised. Nothing writes an entry to disk
  anywhere in the tree, so this is currently inert — but it stops being inert
  the day anything adds a disk cache keyed by entry name.
- Page rotation, colour adjustment, and a configurable downscale filter stay
  out of scope (see Scope), as does anything library- or network-shaped.
