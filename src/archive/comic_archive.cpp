#include "archive/comic_archive.h"

#include <archive.h>
#include <archive_entry.h>

#include <QFileInfo>
#include <QLatin1String>
#include <QMutex>
#include <QMutexLocker>
#include <algorithm>

#include "core/natural_sort.h"

namespace ur {

namespace {

constexpr int kBlockSize = 64 * 1024;

// How much we are willing to reserve up front. The declared size can never
// drive the reservation: it is a number the archive's author writes into the
// header and nothing cross-checks it against the compressed payload, so a
// 188-byte file can ask for a 2 GiB allocation before a single byte is read.
constexpr qint64 kReserveBytes = 1LL * 1024 * 1024;

bool hasImageExtension(const QString& name)
{
    static const char* const kExts[] = {
        ".jpg", ".jpeg", ".png", ".gif", ".webp",
        ".bmp", ".avif", ".jxl", ".tif", ".tiff",
    };
    const QString lower = name.toLower();
    for (const char* ext : kExts) {
        if (lower.endsWith(QLatin1String(ext)))
            return true;
    }
    return false;
}

bool isComicInfo(const QString& name)
{
    return QFileInfo(name).fileName().compare(
               QStringLiteral("ComicInfo.xml"), Qt::CaseInsensitive) == 0;
}

// Archiver droppings that pass the extension test but are not pages.
//
// Compressing a folder on macOS emits an AppleDouble sidecar per file —
// __MACOSX/._page01.jpg — a regular file with an image extension whose '_'
// sorts before every real page name. Left in, they double the reported page
// count and the book opens on an undecodable 96-byte "page".
bool isJunkEntry(const QString& name)
{
    QString norm = name;
    norm.replace(QLatin1Char('\\'), QLatin1Char('/'));   // Windows-authored names
    const QStringList parts = norm.split(QLatin1Char('/'), Qt::SkipEmptyParts);
    for (const QString& part : parts) {
        if (part == QLatin1String("__MACOSX"))
            return true;
    }
    if (parts.isEmpty())
        return true;
    const QString& base = parts.last();
    return base.startsWith(QLatin1Char('.'));   // covers "._foo.jpg" and dotfiles
}

// The single definition of "this member is a page". open() and the readEntry()
// cursor walk MUST agree exactly, because a page's identity is its rank among
// kept entries — names are not unique and cannot be the key (see readEntry).
bool isPageEntry(const QString& name)
{
    return !isComicInfo(name) && !isJunkEntry(name) && hasImageExtension(name);
}

// Entry name as UTF-8, preferring libarchive's UTF-8 accessor.
QString entryName(struct archive_entry* entry)
{
    if (const char* utf8 = archive_entry_pathname_utf8(entry))
        return QString::fromUtf8(utf8);
    if (const char* raw = archive_entry_pathname(entry))
        return QString::fromUtf8(raw);
    return {};
}

// Declared uncompressed size, or -1 when the format did not record one.
qint64 declaredSize(struct archive_entry* entry)
{
    return archive_entry_size_is_set(entry) ? qint64(archive_entry_size(entry))
                                            : -1;
}

// Opens a libarchive read handle for a comic archive. Caller frees it with
// archive_read_free. Format is detected from content, not the extension —
// any cbz/cbr/cb7/cbt that libarchive can identify will open.
struct archive* openHandle(const QString& path)
{
    struct archive* a = archive_read_new();
    if (!a)
        return nullptr;
    archive_read_support_format_zip(a);    // cbz
    archive_read_support_format_rar(a);    // cbr (RAR4)
    archive_read_support_format_rar5(a);   // cbr (RAR5)
    archive_read_support_format_7zip(a);   // cb7
    archive_read_support_format_tar(a);    // cbt
    archive_read_support_filter_all(a);
    if (archive_read_open_filename(
            a, path.toLocal8Bit().constData(), kBlockSize) != ARCHIVE_OK) {
        archive_read_free(a);
        return nullptr;
    }
    return a;
}

QString archiveError(struct archive* a)
{
    const char* msg = archive_error_string(a);
    return msg ? QString::fromUtf8(msg) : QStringLiteral("unknown archive error");
}

// Reads the current entry's data into `out`, refusing to grow past `limit`.
//
// The cap is the point of this function. Nothing else in the process bounds
// how much an archive member expands to, and both the GUI decode path and the
// windowless --probe path run this loop, so an archive that inflates to
// gigabytes turns a catalog scan into an OOM. `stopAfter` > 0 additionally
// stops the decompression once that many bytes are in hand (header probes).
//
// Returns false on any read error, on exceeding the limit, and on a short read
// against a declared size — a truncated member must not look like a complete
// one, or half a JPEG decodes to half a page and nobody is told.
bool readCurrentData(struct archive* a,
                     qint64          declared,
                     qint64          limit,
                     qint64          stopAfter,
                     QByteArray*     out,
                     QString*        error)
{
    const auto fail = [error](const QString& msg) {
        if (error)
            *error = msg;
        return false;
    };

    if (declared > limit) {
        return fail(QStringLiteral("entry declares %1 bytes, over the %2-byte limit")
                        .arg(declared)
                        .arg(limit));
    }

    out->clear();
    if (declared > 0)
        out->reserve(static_cast<qsizetype>(std::min(declared, kReserveBytes)));

    const void* buf = nullptr;
    size_t      len = 0;
    la_int64_t  offset = 0;
    bool        stoppedEarly = false;
    for (;;) {
        const int r = archive_read_data_block(a, &buf, &len, &offset);
        if (r == ARCHIVE_EOF)
            break;
        if (r < ARCHIVE_OK) {
            // Anything below OK (RETRY, WARN, FAILED, FATAL) leaves buf/len
            // undefined; appending them would splice garbage — or a previous
            // block — into the page.
            return fail(archiveError(a));
        }
        if (qint64(out->size()) + qint64(len) > limit) {
            return fail(QStringLiteral("entry exceeds the %1-byte limit").arg(limit));
        }
        out->append(static_cast<const char*>(buf), static_cast<qsizetype>(len));
        if (stopAfter > 0 && qint64(out->size()) >= stopAfter) {
            stoppedEarly = true;
            break;
        }
    }

    if (!stoppedEarly && declared >= 0 && qint64(out->size()) != declared) {
        return fail(QStringLiteral("truncated entry: %1 of %2 bytes")
                        .arg(out->size())
                        .arg(declared));
    }
    return true;
}

} // namespace

struct ComicArchive::Impl {
    QString               path;
    QVector<ArchiveEntry> entries;     // natural-sorted images
    QByteArray            comicInfo;   // raw ComicInfo.xml, if present
    bool                  hasInfo = false;
    bool                  truncated = false;

    // Forward-advancing cursor over the archive in its stored (physical)
    // order. Holds the libarchive read handle between calls so an ascending
    // sequence of readEntry() calls walks through the archive once instead
    // of re-opening each time. All access serialised by `cursorMutex`.
    QMutex                cursorMutex;
    struct archive*       cursor        = nullptr;
    int                   cursorPhysical = -1;   // -1 = positioned before any kept entry

    void closeCursor()
    {
        if (cursor) {
            archive_read_free(cursor);
            cursor = nullptr;
        }
        cursorPhysical = -1;
    }
};

ComicArchive::ComicArchive() : d(std::make_unique<Impl>()) {}
ComicArchive::~ComicArchive()
{
    d->closeCursor();
}

std::unique_ptr<ComicArchive> ComicArchive::open(const QString& path, QString* error)
{
    const auto fail = [error](const QString& msg) -> std::unique_ptr<ComicArchive> {
        if (error)
            *error = msg;
        return nullptr;
    };

    const QFileInfo info(path);
    if (!info.exists())
        return fail(QStringLiteral("File not found: %1").arg(path));
    if (info.isDir())
        return fail(QStringLiteral("Not an archive (it is a directory): %1").arg(path));
    if (!info.isFile())
        return fail(QStringLiteral("Not a regular file: %1").arg(path));

    struct archive* a = openHandle(path);
    if (!a)
        return fail(QStringLiteral("Unsupported or unreadable archive: %1").arg(path));

    auto self = std::unique_ptr<ComicArchive>(new ComicArchive());
    self->d->path = path;

    QVector<ArchiveEntry> images;
    QString truncationReason;
    int physicalCounter = 0;          // rank among image entries in archive order
    struct archive_entry* entry = nullptr;
    for (;;) {
        const int r = archive_read_next_header(a, &entry);
        if (r == ARCHIVE_EOF)
            break;
        if (r < ARCHIVE_WARN) {
            // Keep what we already enumerated. An interrupted download should
            // cost the tail of a chapter, not the whole chapter; every other
            // reader shows the pages that survived.
            truncationReason = archiveError(a);
            self->d->truncated = true;
            break;
        }
        if (archive_entry_filetype(entry) != AE_IFREG)
            continue;   // skip directories, symlinks, devices and other members

        const QString name = entryName(entry);
        if (isComicInfo(name)) {
            // Only the first one: N copies of a 4 GiB-inflating ComicInfo.xml
            // would otherwise cost N decompressions on the --probe path.
            if (!self->d->hasInfo) {
                QByteArray xml;
                if (readCurrentData(a, declaredSize(entry), kMaxComicInfoBytes,
                                    /*stopAfter=*/0, &xml, nullptr)) {
                    self->d->comicInfo = std::move(xml);
                    self->d->hasInfo = true;
                }
                // An oversized or unreadable ComicInfo.xml is simply no
                // metadata — hints never block reading.
            }
        } else if (isPageEntry(name)) {
            ArchiveEntry e;
            e.name = name;
            e.size = std::max<qint64>(0, declaredSize(entry));
            e.physical = physicalCounter++;
            images.append(e);
        }
        // Any other member type is ignored.
    }
    archive_read_free(a);

    if (images.isEmpty()) {
        if (self->d->truncated)
            return fail(QStringLiteral("Corrupt archive: %1").arg(truncationReason));
        return fail(QStringLiteral("No image pages found in archive: %1").arg(path));
    }

    std::sort(images.begin(), images.end(),
              [](const ArchiveEntry& x, const ArchiveEntry& y) {
                  return naturalLess(x.name, y.name);
              });
    for (int i = 0; i < images.size(); ++i)
        images[i].index = i;

    self->d->entries = std::move(images);
    return self;
}

const QString& ComicArchive::sourcePath() const
{
    return d->path;
}

const QVector<ArchiveEntry>& ComicArchive::entries() const
{
    return d->entries;
}

bool ComicArchive::truncated() const
{
    return d->truncated;
}

bool ComicArchive::hasComicInfo() const
{
    return d->hasInfo;
}

QByteArray ComicArchive::comicInfoXml() const
{
    return d->comicInfo;
}

QByteArray ComicArchive::readEntry(int index, QString* error)
{
    return readEntryImpl(index, /*stopAfter=*/0, error);
}

QByteArray ComicArchive::readEntryPrefix(int index, qint64 maxBytes, QString* error)
{
    return readEntryImpl(index, std::max<qint64>(1, maxBytes), error);
}

QByteArray ComicArchive::readEntryImpl(int index, qint64 stopAfter, QString* error)
{
    const auto fail = [error](const QString& msg) -> QByteArray {
        if (error)
            *error = msg;
        return {};
    };

    if (index < 0 || index >= d->entries.size())
        return fail(QStringLiteral("Page index out of range: %1").arg(index));

    const ArchiveEntry want = d->entries.at(index);

    QMutexLocker locker(&d->cursorMutex);

    // If the target is at or behind where the cursor is currently parked, we
    // can't seek backward in a libarchive stream — re-open. Otherwise advance
    // the existing cursor forward, which is what makes ascending prefetch
    // O(n) total instead of O(n^2).
    if (!d->cursor || d->cursorPhysical >= want.physical) {
        d->closeCursor();
        d->cursor = openHandle(d->path);
        if (!d->cursor)
            return fail(QStringLiteral("Could not reopen archive: %1").arg(d->path));
    }

    // The cursor is keyed by PHYSICAL RANK, never by name. Archive members
    // may share a name (and names silently truncate at an embedded NUL), so a
    // name→rank map collapses duplicates: page N would serve page M's bytes
    // and one page would become unreachable, with metadata and data
    // disagreeing and nothing reporting an error.
    int rank = d->cursorPhysical;
    struct archive_entry* entry = nullptr;
    for (;;) {
        const int r = archive_read_next_header(d->cursor, &entry);
        if (r == ARCHIVE_EOF)
            break;
        if (r < ARCHIVE_WARN) {
            const QString msg = archiveError(d->cursor);
            d->closeCursor();
            return fail(QStringLiteral("Read failed: %1").arg(msg));
        }
        if (archive_entry_filetype(entry) != AE_IFREG)
            continue;

        const QString name = entryName(entry);
        if (!isPageEntry(name))
            continue;                 // not one of our image entries
        ++rank;
        d->cursorPhysical = rank;
        if (rank == want.physical) {
            QByteArray data;
            QString    readError;
            if (!readCurrentData(d->cursor, declaredSize(entry), kMaxEntryBytes,
                                 stopAfter, &data, &readError)) {
                // The cursor is now parked mid-entry on a stream we no longer
                // trust; force a re-open for the next request.
                d->closeCursor();
                return fail(QStringLiteral("Could not read %1: %2")
                                .arg(want.name, readError));
            }
            // Cursor stays parked on this entry; the next ascending request
            // will resume from archive_read_next_header.
            return data;
        }
        if (rank > want.physical)
            break;                    // overshot: the archive changed under us
    }

    // Walked off the end without finding it — the archive may be malformed.
    d->closeCursor();
    return fail(QStringLiteral("Entry not found in archive: %1").arg(want.name));
}

} // namespace ur
