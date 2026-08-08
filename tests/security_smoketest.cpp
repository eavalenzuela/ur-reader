// Regression tests for the hostile-archive handling: what an archive is
// allowed to make this process allocate, and which entry's bytes a page index
// is allowed to resolve to.
//
// Every fixture here is generated at run time into a temp directory — a
// decompression bomb has no business living in the source tree, and the ones
// that matter are defined by their *headers*, which is exactly what a zip
// writer of our own lets us control. Entries are STORED (no compression), so
// the fixtures stay small and the checks stay about the reader, not zlib.
//
//   security_smoketest

#include <QByteArray>
#include <QBuffer>
#include <QFile>
#include <QImage>
#include <QImageReader>
#include <QTemporaryDir>
#include <QTextStream>
#include <QVector>

#include "archive/comic_archive.h"
#include "decode/decode_limits.h"
#include "decode/page_cache.h"
#include "model/book.h"
#include "model/comic_info.h"

namespace {

quint32 crc32Of(const QByteArray& data)
{
    static quint32 table[256];
    static bool built = false;
    if (!built) {
        for (quint32 i = 0; i < 256; ++i) {
            quint32 c = i;
            for (int k = 0; k < 8; ++k)
                c = (c & 1) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
            table[i] = c;
        }
        built = true;
    }
    quint32 c = 0xFFFFFFFFu;
    for (char ch : data)
        c = table[(c ^ quint8(ch)) & 0xFF] ^ (c >> 8);
    return c ^ 0xFFFFFFFFu;
}

void put16(QByteArray& b, quint16 v) { b.append(char(v & 0xFF)); b.append(char(v >> 8)); }
void put32(QByteArray& b, quint32 v)
{
    for (int i = 0; i < 4; ++i)
        b.append(char((v >> (8 * i)) & 0xFF));
}

struct ZipMember {
    QByteArray name;
    QByteArray data;
    // What the *header* claims the uncompressed size is. -1 = tell the truth.
    // The point of the fixture is usually that it lies.
    qint64 declaredSize = -1;
};

// Minimal STORED-only zip writer. `truncateTo` > 0 cuts the finished file
// short, which is what an interrupted download looks like.
bool writeZip(const QString& path, const QVector<ZipMember>& members,
              int truncateTo = 0)
{
    QByteArray out;
    QByteArray central;
    for (const ZipMember& m : members) {
        const quint32 offset = quint32(out.size());
        const quint32 crc = crc32Of(m.data);
        const quint32 declared = quint32(m.declaredSize < 0 ? m.data.size()
                                                            : m.declaredSize);
        out.append("PK\x03\x04", 4);
        put16(out, 20); put16(out, 0); put16(out, 0);   // version, flags, method
        put16(out, 0);  put16(out, 0);                  // mtime, mdate
        put32(out, crc);
        put32(out, quint32(m.data.size()));             // compressed size
        put32(out, declared);                           // uncompressed size
        put16(out, quint16(m.name.size())); put16(out, 0);
        out.append(m.name);
        out.append(m.data);

        central.append("PK\x01\x02", 4);
        put16(central, 20); put16(central, 20);
        put16(central, 0); put16(central, 0);
        put16(central, 0); put16(central, 0);
        put32(central, crc);
        put32(central, quint32(m.data.size()));
        put32(central, declared);
        put16(central, quint16(m.name.size()));
        put16(central, 0); put16(central, 0); put16(central, 0);
        put16(central, 0); put32(central, 0);
        put32(central, offset);
        central.append(m.name);
    }
    const quint32 centralOffset = quint32(out.size());
    out.append(central);
    out.append("PK\x05\x06", 4);
    put16(out, 0); put16(out, 0);
    put16(out, quint16(members.size())); put16(out, quint16(members.size()));
    put32(out, quint32(central.size()));
    put32(out, centralOffset);
    put16(out, 0);

    if (truncateTo > 0 && truncateTo < out.size())
        out.truncate(truncateTo);

    QFile f(path);
    if (!f.open(QIODevice::WriteOnly))
        return false;
    return f.write(out) == out.size();
}

// A real PNG of the given dimensions, so QImageReader::size() reports them.
// `realPixels` false emits a header with a junk image body: a few hundred
// bytes that claim to be enormous, which is the whole trick.
QByteArray makePng(int w, int h, QRgb colour, bool realPixels = true)
{
    if (realPixels) {
        QImage img(w, h, QImage::Format_RGB32);
        img.fill(colour);
        QByteArray out;
        QBuffer buf(&out);
        buf.open(QIODevice::WriteOnly);
        img.save(&buf, "PNG");
        return out;
    }
    // Take a real 1x1 PNG and rewrite its IHDR width/height. The header is
    // all QImageReader::size() reads.
    QByteArray png = makePng(1, 1, colour, true);
    const int ihdr = png.indexOf("IHDR");
    if (ihdr < 0)
        return png;
    auto poke = [&png](int at, quint32 v) {
        for (int i = 0; i < 4; ++i)
            png[at + i] = char((v >> (8 * (3 - i))) & 0xFF);
    };
    poke(ihdr + 4, quint32(w));
    poke(ihdr + 8, quint32(h));
    // The chunk CRC covers the type and the data; without fixing it the
    // decoder rejects the file outright and the test proves nothing.
    poke(ihdr + 17, crc32Of(png.mid(ihdr, 17)));
    return png;
}

} // namespace

int main()
{
    QTextStream out(stdout);
    QTemporaryDir dir;
    if (!dir.isValid()) {
        QTextStream(stderr) << "could not create a temp dir\n";
        return 2;
    }

    int passed = 0;
    int failed = 0;
    const auto check = [&](const char* what, bool ok) {
        out << (ok ? "  PASS  " : "  FAIL  ") << what << "\n";
        ok ? ++passed : ++failed;
    };

    const QByteArray pageA = makePng(4, 4, qRgb(10, 10, 10));
    const QByteArray pageB = makePng(8, 8, qRgb(250, 250, 250));

    // --- an entry whose header claims 2 GiB ---------------------------------
    // The declared size is attacker-controlled and never cross-checked against
    // the payload, so it must not reach an allocation. A 300-byte file used to
    // be enough to make this process ask the kernel for 2.1 GB.
    {
        const QString path = dir.filePath(QStringLiteral("liar.cbz"));
        writeZip(path, {{"page1.png", pageA, 0x7FFFFFF0LL},
                        {"page2.png", pageB, -1}});
        QString error;
        auto ar = ur::ComicArchive::open(path, &error);
        check("lying header: archive still opens", ar != nullptr);
        if (ar) {
            QString readError;
            const QByteArray data = ar->readEntry(0, &readError);
            check("lying header: read is refused", data.isEmpty());
            check("lying header: refusal carries a reason", !readError.isEmpty());
            check("lying header: the honest entry still reads",
                  ar->readEntry(1, nullptr) == pageB);
        }
    }

    // --- a truncated entry must not look like a complete one ----------------
    {
        const QString path = dir.filePath(QStringLiteral("short.cbz"));
        writeZip(path, {{"page1.png", pageA, pageA.size() + 5000},
                        {"page2.png", pageB, -1}});
        QString error;
        auto ar = ur::ComicArchive::open(path, &error);
        if (ar) {
            QString readError;
            const QByteArray data = ar->readEntry(0, &readError);
            check("short entry: read fails rather than returning a partial page",
                  data.isEmpty() && !readError.isEmpty());
        } else {
            check("short entry: read fails rather than returning a partial page",
                  false);
        }
    }

    // --- duplicate entry names ----------------------------------------------
    // The page list is keyed by index; if the archive cursor resolves by name
    // instead, two entries sharing a name collapse: one page is served twice
    // and the other becomes unreachable, with entries()[i].size describing
    // bytes readEntry(i) never returns.
    {
        const QString path = dir.filePath(QStringLiteral("dupes.cbz"));
        writeZip(path, {{"page1.png", pageA, -1},
                        {"page1.png", pageB, -1},
                        {"page2.png", pageA, -1}});
        QString error;
        auto ar = ur::ComicArchive::open(path, &error);
        check("duplicate names: every entry is listed",
              ar && ar->entries().size() == 3);
        if (ar && ar->entries().size() == 3) {
            const QByteArray d0 = ar->readEntry(0, nullptr);
            const QByteArray d1 = ar->readEntry(1, nullptr);
            check("duplicate names: the two entries serve different bytes",
                  d0 != d1);
            check("duplicate names: bytes match the listed sizes",
                  d0.size() == ar->entries().at(0).size
               && d1.size() == ar->entries().at(1).size);
        }
    }

    // --- archiver droppings are not pages -----------------------------------
    {
        const QString path = dir.filePath(QStringLiteral("macjunk.cbz"));
        writeZip(path, {{"__MACOSX/._page01.jpg", QByteArray(96, '\0'), -1},
                        {"__MACOSX/._page02.jpg", QByteArray(96, '\0'), -1},
                        {".hidden.png", pageA, -1},
                        {"page01.png", pageA, -1},
                        {"page02.png", pageB, -1}});
        QString error;
        auto ar = ur::ComicArchive::open(path, &error);
        check("mac sidecars and dotfiles are not pages",
              ar && ar->entries().size() == 2);
        if (ar && ar->entries().size() == 2) {
            check("mac sidecars: the first page is a real page",
                  ar->readEntry(0, nullptr) == pageA);
        }
    }

    // --- a truncated archive is readable up to the damage -------------------
    {
        const QString whole = dir.filePath(QStringLiteral("whole.cbz"));
        QVector<ZipMember> members;
        for (int i = 0; i < 6; ++i)
            members.append({QByteArray("page0") + QByteArray::number(i) + ".png",
                            pageA, -1});
        writeZip(whole, members);
        const qint64 fullSize = QFile(whole).size();
        const QString path = dir.filePath(QStringLiteral("cut.cbz"));
        writeZip(path, members, int(fullSize * 0.5));

        QString error;
        auto ar = ur::ComicArchive::open(path, &error);
        check("truncated archive: opens on the salvageable pages", ar != nullptr);
        if (ar) {
            check("truncated archive: reports that it is damaged", ar->truncated());
            check("truncated archive: has pages", !ar->entries().isEmpty());
            check("truncated archive: an intact page still reads",
                  ar->readEntry(0, nullptr) == pageA);
        }
    }

    // --- an oversized ComicInfo.xml is no metadata, not a 4 GB allocation ---
    {
        const QString path = dir.filePath(QStringLiteral("bigmeta.cbz"));
        QByteArray xml = "<?xml version='1.0'?><ComicInfo><Title>";
        xml.append(QByteArray(int(ur::kMaxComicInfoBytes) + 1024, 'A'));
        xml.append("</Title></ComicInfo>");
        writeZip(path, {{"ComicInfo.xml", xml, -1}, {"page1.png", pageA, -1}});
        QString error;
        auto ar = ur::ComicArchive::open(path, &error);
        check("oversized ComicInfo: archive opens", ar != nullptr);
        if (ar) {
            check("oversized ComicInfo: dropped rather than read in",
                  !ar->hasComicInfo());
            check("oversized ComicInfo: the pages are unaffected",
                  ar->entries().size() == 1);
        }
    }

    // --- ComicInfo fields are bounded ---------------------------------------
    // --probe echoes <Title> to stdout, where a library parses it into its
    // catalog and renders it: an unbounded field crosses a process boundary.
    {
        QByteArray xml = "<?xml version='1.0'?><ComicInfo><Title>";
        xml.append(QByteArray(100000, 'A'));
        xml.append("</Title><Series>");
        xml.append(QByteArray(100000, 'B'));
        xml.append("</Series>");
        for (int i = 0; i < 20000; ++i) {
            xml.append("<Page Image='" + QByteArray::number(i)
                       + "' DoublePage='true'/>");
        }
        xml.append("</ComicInfo>");
        const ur::ComicInfoHints hints = ur::ComicInfoHints::parse(xml);
        check("ComicInfo: <Title> is capped", hints.title.size() <= 512);
        check("ComicInfo: <Series> is capped", hints.series.size() <= 512);
        check("ComicInfo: page hints are capped", hints.pages.size() <= 4096);
    }

    // --- decode ceilings ----------------------------------------------------
    {
        ur::applyImageDecodeLimits();
        check("decode: the allocation limit is stated, not inherited",
              QImageReader::allocationLimit() == ur::kImageAllocationLimitMb);

        const QByteArray huge = makePng(40000, 40000, qRgb(1, 2, 3),
                                        /*realPixels=*/false);
        QBuffer buf;
        buf.setData(huge);
        buf.open(QIODevice::ReadOnly);
        QImageReader reader(&buf);
        QString sizeError;
        check("decode: a 40000x40000 header is rejected before allocating",
              !ur::decodableSize(reader.size(), &sizeError));
        check("decode: the rejection says why", !sizeError.isEmpty());
        check("decode: an ordinary page passes",
              ur::decodableSize(QSize(2000, 3000), nullptr));
    }

    // --- the cache budget applies to oversized pages too --------------------
    {
        ur::PageCache cache(4LL * 1000 * 1000);
        cache.put(0, QImage(1000, 1000, QImage::Format_ARGB32));   // 4 MB, fits
        check("cache: a page inside the budget is kept", cache.contains(0));
        cache.put(1, QImage(2000, 2000, QImage::Format_ARGB32));   // 16 MB
        check("cache: a page larger than the whole budget is not retained",
              !cache.contains(1));
    }

    out << "security smoke test: " << passed << " passed, " << failed
        << " failed\n";
    return failed == 0 ? 0 : 1;
}
