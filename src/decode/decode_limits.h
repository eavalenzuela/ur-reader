#pragma once

#include <QImageReader>
#include <QSize>
#include <QString>

namespace ur {

// Ceilings on what one page image may cost to decode.
//
// A page's decoded size is chosen by whoever wrote the archive, not by us, and
// it is not bounded by the file's size: a 2 KB .cbz can declare a 20000x20000
// image and cost 1.6 GB to decode. Qt does have a default allocation limit,
// but it is an *implicit* default that any wrapper script or desktop session
// can raise (QT_IMAGEIO_MAXALLOC, or setAllocationLimit(0) for unlimited) —
// so the reader states its own rather than inheriting a number it never chose.
//
// MODULE: decode/cache service.

inline constexpr int    kImageAllocationLimitMb = 128;
inline constexpr qint64 kMaxDecodePixels        = 80LL * 1000 * 1000;   // 80 MP

// Call once per process, before any decode. Cheap, static, needs no
// QCoreApplication — so the windowless --cover path can call it too.
inline void applyImageDecodeLimits()
{
    QImageReader::setAllocationLimit(kImageAllocationLimitMb);
}

// Rejects an image by its *declared* dimensions, before any pixels are
// allocated. QImageReader::size() reads only the header, so this costs
// nothing and turns a decompression bomb into an error message.
inline bool decodableSize(const QSize& size, QString* error)
{
    if (!size.isValid() || size.isEmpty())
        return true;   // unknown size: let the decoder and its own limit decide
    const qint64 pixels = qint64(size.width()) * qint64(size.height());
    if (pixels > kMaxDecodePixels) {
        if (error) {
            *error = QStringLiteral("page is %1x%2 (%3 MP), over the %4 MP limit")
                         .arg(size.width())
                         .arg(size.height())
                         .arg(pixels / 1000000)
                         .arg(kMaxDecodePixels / 1000000);
        }
        return false;
    }
    return true;
}

} // namespace ur
