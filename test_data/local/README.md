# Local-only test fixtures

Gitignored. Drop archives here that cannot be checked in, and the CTest suite
picks them up automatically — `archive`, `model`, `decode` and `probe` all run
against every file found.

It exists for two cases:

- **Formats we cannot synthesise.** There is no free RAR compressor, so no
  `sample.cbr` can be generated and committed. Copy a real `.cbr` here to get
  RAR coverage.
- **Real-world archives.** Scene releases carry conventions no 5 KB synthetic
  fixture reproduces: hundreds of pages, entries stored out of order, mixed
  jpg/png/webp, CJK member names.

Nothing here is required. A checkout without it just runs fewer tests.

Note that big fixtures make `ctest` slow — a 338 MB CBR adds a few seconds per
test that touches it.
