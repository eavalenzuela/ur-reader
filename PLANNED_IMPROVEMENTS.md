# Planned improvements & features

Fresh plan for this pass. Ten improvements to existing behavior, five new
features. Each lands with matching README/DESIGN updates where user-visible.

## Improvements

1. **Fix `stratifiedSample` division-by-zero** — `sampleCount == 1` with
   `total > 1` divides by `sampleCount - 1`; return the midpoint instead.
2. **Implement the documented `D` double-page toggle** — DESIGN.md specifies
   `D` toggles double-page, but no key or menu is wired; persist per-book.
3. **Implement the documented `G` go-to-page dialog** — DESIGN.md lists
   `G` = go to page; add the dialog plus a context-menu entry.
4. **End-of-book affordance** — the `reachedEnd` signal is emitted but never
   consumed; show a transient overlay, and emit it from scroll mode too.
5. **Wire `AppConfig.pageGap` / `prefetchAhead` / `prefetchBehind` into the
   views** — all three config fields exist but the views hard-code values.
6. **Scrubber click-to-jump** — clicking the slider track currently
   page-steps; a reader scrubber should jump straight to the clicked page.
7. **Decode-failure placeholder** — `DecodeService::pageFailed` is ignored,
   leaving a silent blank; render an error placeholder page in both views.
8. **Anchor-preserving reflow in scroll mode** — when an earlier page decodes
   with a different height the whole stack shifts under the reader; keep the
   current page anchored through the relayout.
9. **`--help` / `--version` flags** — `--help` currently exits 2 as an
   "unknown option"; add both, print full usage, and tighten `--probe` /
   `--cover` detection to exact matches.
10. **`util_smoketest` for core + CLI logic** — natural sort, stratified
    sampling, and `CliOptions::parse` have no direct tests; add one in the
    existing per-module smoke-test style.

## New features

1. **Zoom & pan in paged mode** — Ctrl+wheel / `+` `-` `0`; drag pans when
   zoomed in. Per-session per DESIGN.md ("Zoom & pan"), never persisted.
2. **In-app fit-mode control** — fit is persisted and applied but there is no
   way to change it in-app; `Z` cycles modes, context menu gets a Fit submenu.
3. **Reading-direction toggle** — `R` + context menu flips RTL/LTR mid-book
   (click zones, spread layout, scrubber direction), persisted per-book.
4. **Per-page spread-override control** — the progress schema persists
   `spread_overrides` but there is no runtime UI; `O` / context menu cycles
   auto → pair → single for the current page.
5. **ComicInfo series/volume/title metadata** — parse `<Title>`, `<Series>`,
   `<Volume>`, `<Number>` and let `--probe` prefer real metadata over the
   filename heuristics.
