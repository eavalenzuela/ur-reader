#pragma once

#include <QString>
#include <QByteArray>
#include <QVector>
#include <memory>

namespace ur {

// One file inside the archive.
struct ArchiveEntry {
    int     index = -1;      // position in the filtered, natural-sorted list
    int     physical = -1;   // rank among kept entries in archive's stored order
    QString name;            // path within the archive
    qint64  size = 0;        // uncompressed size *as declared by the header*
};

// Hard ceilings on what a single archive member may cost this process.
//
// Every byte an archive member expands to is chosen by whoever built the
// archive, not by us: a 4 MiB .cbz can hold an entry that inflates to
// gigabytes, and a 188-byte one can *claim* it will. Both the page decoders
// and the windowless --probe path (which reads ComicInfo.xml) run that
// decompression, so without a ceiling a catalog scan can be made to OOM its
// host. These are deliberately generous for real comics — a 256 MB page is
// already far past anything a scanner produces.
inline constexpr qint64 kMaxEntryBytes     = 256LL * 1024 * 1024;  // one page
inline constexpr qint64 kMaxComicInfoBytes = 4LL * 1024 * 1024;    // metadata sidecar

// Read-only access to a comic archive. Accepts cbz (Zip), cbr (RAR4/RAR5),
// cb7 (7z), and cbt (Tar). Format is detected by libarchive from file
// content, not the filename, so a mis-extensioned archive still opens.
// Wraps libarchive. Pure C++ — no Qt GUI, not a QObject.
//
// NOTE: cbr (RAR) is a sequential-access format; extracting entry N may
// require re-scanning from the start. Callers should request entries in
// roughly ascending order — the decode prefetcher already does.
//
// MODULE: archive layer (independently testable, no GUI).
class ComicArchive {
public:
    // Opens `path` and builds the image-entry list, natural-sorted. Non-image
    // members are excluded from entries(), as are archiver droppings that
    // merely look like images (a Mac's __MACOSX/._page01.jpg sidecar is a
    // regular file with a .jpg name, sorts before every real page, and would
    // otherwise both double the page count and open the book on a broken
    // page). A ComicInfo.xml member, if present, is detected and its bytes
    // stashed for the model layer to parse (see comicInfoXml).
    //
    // A truncated archive still opens on the members that were readable —
    // an interrupted download should cost you the tail of a chapter, not the
    // whole chapter. Check truncated(). Returns nullptr only when nothing
    // usable was found; `error` gets a reason.
    static std::unique_ptr<ComicArchive> open(const QString& path, QString* error);

    const QString&               sourcePath() const;
    const QVector<ArchiveEntry>& entries() const;   // natural-sorted images

    // True when header enumeration hit corrupt/truncated data and stopped
    // early: entries() holds what was readable up to that point.
    bool truncated() const;

    // ComicInfo.xml passthrough: the raw bytes, parsed by ComicInfoHints in
    // the model layer (direction + per-page spread hints, and the --probe
    // metadata). Capped at kMaxComicInfoBytes; only the first such member in
    // the archive is read.
    bool       hasComicInfo() const;
    QByteArray comicInfoXml() const;   // raw, unparsed; empty if absent

    // Extracts the raw decompressed bytes of one entry, refusing to grow past
    // kMaxEntryBytes. Internally keeps a single forward-advancing libarchive
    // cursor protected by a mutex: an ascending sequence of reads only opens
    // the archive once and walks through it in order, which is the fast path
    // for RAR (a sequential-access format). A request behind the cursor
    // re-opens the archive and walks from the start. Concurrent calls are
    // serialised; decode workers can still run the image-decode step in
    // parallel.
    //
    // Returns an empty array on failure and always sets `error` when it does —
    // a partial read of a truncated member is a failure, not a short success,
    // because half a JPEG decodes to half a page with no complaint.
    QByteArray readEntry(int index, QString* error);

    // The first `maxBytes` of an entry, stopping the decompression there.
    // QImageReader::size() only needs an image's header, so mode detection at
    // startup must not pay for (or allocate) whole pages.
    QByteArray readEntryPrefix(int index, qint64 maxBytes, QString* error);

    ~ComicArchive();

private:
    ComicArchive();
    QByteArray readEntryImpl(int index, qint64 stopAfter, QString* error);

    struct Impl;
    std::unique_ptr<Impl> d;
};

} // namespace ur
