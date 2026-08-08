# Planned improvements & features

The previous pass (ten improvements, five features) landed in full. This pass
came out of an adversarial review — a 30-archive malicious corpus plus GUI
harnesses — and is a list of things that were *wrong*, not things that were
missing. Each item below is the defect as measured, and what was done about it.

## Landed: hostile-archive handling

1. **Unbounded decompression.** `readCurrentData` appended blocks with no cap
   on total bytes. A 4 MB `.cbz` whose `ComicInfo.xml` inflates from 4 GiB of
   zeros drove `--probe` — the windowless path a library scanner runs on every
   file — to 12.6 GB RSS in 13 s, or `bad_alloc` under a memory cap. Reads are
   now capped (256 MB per page, 4 MB for `ComicInfo.xml`), and only the first
   `ComicInfo.xml` member is read. Same file now probes in 22 MB / 0.00 s.
2. **Attacker-declared size drove `reserve()`.** A 188-byte archive claiming
   `0x7FFFFFF0` uncompressed produced a single ~2.1 GB allocation before any
   data was read. Declared size now only ever *rejects* an entry; the buffer is
   reserved against a fixed 1 MB ceiling.
3. **Unbounded `ComicInfo` fields echoed into `--probe` stdout.** A 50 MB
   `<Title>` became 50 MB of JSON on stdout, parsed and stored by the library
   on the other side of the pipe. `<Title>`/`<Series>` are capped at 512 chars,
   page hints at 4096 entries.
4. **No stated image-decode limit.** There was no `setAllocationLimit` call
   anywhere and no dimension check at any decode site, so the only ceiling was
   Qt's implicit default — which `QT_IMAGEIO_MAXALLOC` can raise to unlimited.
   The limit is now stated explicitly (128 MB) and every decode site rejects
   headers over 80 MP first. A 345-byte archive declaring 40000x40000 now fails
   in 0.06 s / 53 MB, with or without the environment override.
5. **In-flight decodes were outside the cache budget.** The LRU counted only
   delivered images, so a prefetch fan-out across every core held several times
   the configured budget in images the cache had never seen; and a page larger
   than the whole budget was exempt from eviction entirely. There is now an
   in-flight byte reservation (half the cache budget, estimated from the pages
   the book has already shown us) with a pending queue, and the cache drops an
   oversized page instead of pinning it.
6. **Startup decompressed 20 whole entries on the GUI thread before the window
   existed.** Mode detection only needs image *headers*; it now reads a 64 KB
   prefix per sampled page, which is cheap enough that it runs on every open —
   which in turn is what lets the decoder size its budget before the first page
   decodes.
7. **Duplicate entry names served the wrong bytes.** The archive cursor
   resolved a page by *name* while the page list was keyed by *index*, so
   entries sharing a name collapsed: one page rendered twice, the other became
   unreachable, and `entries()[i].size` described bytes `readEntry(i)` never
   returned. The cursor is keyed by physical rank now, and names are not used
   for lookup at all.
8. **`readEntry` reported success for truncated reads.** Errors below
   `ARCHIVE_WARN` were swallowed and the partial buffer returned with `*error`
   never set — `--cover` failed with an empty reason, and a half-decompressed
   JPEG reached the decoder as if complete. Reads now fail on any error, on
   exceeding the cap, and on falling short of a declared size, always with a
   reason.
9. **Signed-overflow UB on `open_count`/`pair_offset`.** Both are handled in
   ur-core now (clamped on load, `beginSession()` owns the increment); the
   reader adopted `beginSession()` rather than hand-rolling the ritual.
10. **`--probe=<path>` was detected then rejected.** The subcommand detector
    accepts the `=` form; the argument parser threw the value away and reported
    "missing `<path>`". Fixed, and covered in `probe_smoketest`.

## Landed: correctness & usability

11. **SIGSEGV on quit after reading in scroll mode.** Tearing down the scene
    resets a scrollbar, which emitted `pageChanged` into an already-freed
    `Impl` — and the crashing state was the state that gets persisted, so every
    later launch of that book crashed too. The root cause went deeper than the
    signal: the views are child widgets and outlived the `DecodeService` and
    `Book` they hold pointers to. The window now deletes its views while
    everything they refer to is still alive, each view unhooks itself before
    its scene dies, and the decoder pointer is guarded.
12. **Every page ever visited was retained forever.** `ScrollView` gave each
    page a permanent pixmap and never cleared one, so the cache budget was
    fiction; worse, the *hidden* view was fed every page decoded for the
    visible one. Pixmaps outside the reading window are released (the layout
    keeps its own record of page sizes so nothing reflows), and a view is only
    given the book once its mode is actually shown. 120 pages of 800x3000
    measured 1177 MB before, 125 MB after.
13. **Spread detection never updated after a decode.** Units were grouped from
    whatever sizes were known at `setBook()` — on a resumed book, none of them
    — and nothing regrouped them. Verified wrong for ~60 % of pages on first
    open and *every* page on resume. Pages now re-pair when their real size
    contradicts the assumption, returning the reader to the page they asked
    for.
14. **Mac-created CBZs opened on a broken page with double the page count.**
    `__MACOSX/._page01.jpg` sidecars and dotfiles are filtered out.
15. **Dragging did not scroll in scroll mode**, and the toolbar hid itself
    mid-scrubber-drag in fullscreen. Press-vs-drag is decided on release now,
    the scroll view has a scrollbar as a position cue, and chrome hiding is
    inhibited while the scrubber is held.
16. **`completed` never latched in double-page mode** when the last unit was a
    pair, so finished volumes never left the library's "Reading" shelf. The
    flag is judged from the last page of the current unit, via ur-core's
    `markPosition()`.
17. **Progress was rewritten unconditionally** on every timer fire and every
    close, waking the library's file watcher for nothing. Writes are now
    debounced on content with `ProgressData::sameStateAs`, and a failed write
    is reported instead of discarded. Measured: one write per session start,
    one per page turn, none while idle.
18. **A truncated archive was entirely unreadable.** It now opens on the pages
    that survived and says so once.
19. **Half the documented view options had no control anywhere**, and the
    config file was never written. There is a **View options** submenu
    (auto-trim, snap, cover-alone, pair-offset, background) plus `T`/`S`, and
    the defaults are written to the config file on first run.
20. **Nothing in the app told you the keybindings existed.** Window-level keys
    are real `QAction`s with shortcuts, so the context menu renders them; `F1`
    / `?` opens the full list; the menu gained Next/Previous/First/Last.
21. **Clicking the scrubber killed the reading keys** until you tabbed twice
    (focus stayed on the slider, where Space does nothing and the arrows moved
    the slider — backwards, in RTL). Focus returns to the view.
22. **Click-paging died while zoomed**, with `0` the only way back, and fitted
    pages dropped you into the vertical middle of every page. Both fixed;
    panning now carries across a page turn.
23. **Fit modes silently re-fitted the invisible paged view** when used in
    scroll mode. The Fit menu is disabled there and `Z` says why.
24. **Doc/code drift**: the directory-as-archive error message, a
    `chromeRequested` signal that was never emitted or connected, the
    "ComicInfo unused in v1" header comments, the schema-migration claim, the
    sample-size claim, and `README`'s "everything is in the context menu".
    Corrected in code or in the docs, whichever was wrong.
25. **CTest ran nothing.** Eight smoke tests were built and never registered,
    and the GUI ones wrote PNGs into `test_data/` relative to the working
    directory. All are registered now, with a scratch `HOME`/`XDG_*`, and grabs
    go to a temp dir.

## Not done, on purpose

- **Open a book from inside the app** — no file dialog, drag-and-drop, or
  recent files; and no "next volume" at end-of-book. Both are real gaps, but
  they are the first steps toward the catalog the reader deliberately does not
  own. If they land, "next volume" wants a library handshake, not a filesystem
  guess.
- **O(pages) hot paths** — `ScrollView::currentPage()`, its layout pass, and
  `PagedView::unitIndexForPage` are linear scans. Correct at any size; a
  100,000-page book will feel it. Wants a binary search over page tops and an
  index, not a rewrite.
- **Entry-name sanitisation** — names are never sanitised, and nothing writes
  an archive entry to disk anywhere in the tree, so path traversal has no sink
  today. Cheap insurance to add; a hard requirement the day anything adds a
  disk cache keyed by entry name.
- **Fit modes in scroll mode** — scroll mode fits the viewport width by
  definition. Rather than implement whole/original there, the control is
  disabled and says so.
