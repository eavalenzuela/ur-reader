#include "decode/decode_service.h"

#include <QBuffer>
#include <QImageReader>
#include <QRunnable>
#include <QThread>
#include <algorithm>

#include "archive/comic_archive.h"
#include "decode/auto_trim.h"
#include "decode/decode_limits.h"
#include "model/book.h"

namespace ur {

namespace {

// What we assume a not-yet-seen page will cost, for the in-flight budget: a
// 2000x3000 page at 4 bytes per pixel. Pages whose size the model already
// knows are charged their real cost instead.
constexpr qint64 kUnknownPageBytes = 24LL * 1024 * 1024;

// Longest pending queue we keep. Beyond this the requests are stale prefetch
// intentions from scrolling the user has already moved past.
constexpr int kMaxPending = 64;

} // namespace

DecodeService::DecodeService(Book* book, qint64 cacheBudgetBytes, QObject* parent)
    : QObject(parent)
    , m_book(book)
    , m_cache(cacheBudgetBytes)
{
    m_pool.setMaxThreadCount(std::max(2, QThread::idealThreadCount()));
    // Half the cache budget, so worst case the delivered set and the in-flight
    // set together stay near the number the user configured. Never below one
    // page, or nothing would ever start.
    m_inFlightBudget = std::max(kUnknownPageBytes, cacheBudgetBytes / 2);

    // Seed the "what does a page of this book cost" estimate from whatever
    // the startup header probe already learned. Comic pages are near-uniform,
    // so one known page predicts the rest far better than a fixed guess — and
    // the very first prefetch fan-out happens before any page has decoded.
    if (m_book) {
        for (int i = 0; i < m_book->pageCount(); ++i) {
            const Page& p = m_book->page(i);
            if (p.sizeKnown && !p.pixelSize.isEmpty()) {
                m_typicalBytes = std::max<qint64>(
                    m_typicalBytes,
                    qint64(p.pixelSize.width()) * p.pixelSize.height() * 4);
            }
        }
    }
}

DecodeService::~DecodeService()
{
    // Drop queued work and let running decodes finish before teardown. Any
    // queued deliver() events targeting this object are cleared by ~QObject.
    m_pool.clear();
    m_pool.waitForDone();
}

void DecodeService::request(int pageIndex)
{
    if (!m_book || pageIndex < 0 || pageIndex >= m_book->pageCount())
        return;

    if (const QImage* cached = m_cache.get(pageIndex)) {
        emit pageReady(pageIndex, *cached);
        return;
    }
    if (m_inFlight.contains(pageIndex) || m_pending.contains(pageIndex))
        return;

    admit(pageIndex);
}

void DecodeService::setFocus(int pageIndex, int aheadCount, int behindCount)
{
    if (!m_book)
        return;

    const int count = m_book->pageCount();
    const int first = std::max(0, pageIndex - behindCount);
    const int last  = std::min(count - 1, pageIndex + aheadCount);

    // Focused page first, then fan outward so the nearest neighbours decode
    // soonest. Requests in reading order keep sequential archives happy.
    request(pageIndex);
    const int reach = std::max(aheadCount, behindCount);
    for (int d = 1; d <= reach; ++d) {
        if (pageIndex + d <= last)
            request(pageIndex + d);
        if (pageIndex - d >= first)
            request(pageIndex - d);
    }
}

void DecodeService::setAutoTrim(bool on)
{
    const bool prev = m_autoTrim.exchange(on, std::memory_order_relaxed);
    if (prev == on)
        return;
    // Cached images carry the previous trim state, so toss them; in-flight
    // decodes will pick up the new flag and arrive trimmed (or not).
    m_cache.clear();
}

qint64 DecodeService::estimatedBytes(int pageIndex) const
{
    if (!m_book || pageIndex < 0 || pageIndex >= m_book->pageCount())
        return kUnknownPageBytes;
    const Page& page = m_book->page(pageIndex);
    if (!page.sizeKnown || page.pixelSize.isEmpty())
        return std::max(kUnknownPageBytes, m_typicalBytes);
    return qint64(page.pixelSize.width()) * page.pixelSize.height() * 4;
}

void DecodeService::admit(int pageIndex)
{
    const qint64 estimate = estimatedBytes(pageIndex);

    // Always let the first decode through, whatever it costs: the page the
    // user is looking at has to render even if it alone blows the budget.
    if (!m_inFlight.isEmpty() && m_inFlightBytes + estimate > m_inFlightBudget) {
        m_pending.append(pageIndex);
        while (m_pending.size() > kMaxPending)
            m_pending.removeFirst();
        return;
    }
    enqueueDecode(pageIndex, estimate);
}

void DecodeService::pumpPending()
{
    while (!m_pending.isEmpty()) {
        const int next = m_pending.first();
        if (m_cache.contains(next) || m_inFlight.contains(next)) {
            m_pending.removeFirst();
            continue;
        }
        const qint64 estimate = estimatedBytes(next);
        if (!m_inFlight.isEmpty() && m_inFlightBytes + estimate > m_inFlightBudget)
            return;
        m_pending.removeFirst();
        enqueueDecode(next, estimate);
    }
}

void DecodeService::enqueueDecode(int pageIndex, qint64 estimate)
{
    m_inFlight.insert(pageIndex, estimate);
    m_inFlightBytes += estimate;

    m_pool.start(QRunnable::create([this, pageIndex]() {
        QString error;
        QImage  image;

        QByteArray bytes = m_book->archive()->readEntry(pageIndex, &error);
        if (bytes.isEmpty()) {
            if (error.isEmpty())
                error = QStringLiteral("no page data");
        } else {
            QBuffer buffer(&bytes);
            buffer.open(QIODevice::ReadOnly);
            QImageReader reader(&buffer);
            reader.setAutoTransform(true);
            // Check the header's declared dimensions before asking for any
            // pixels — a 2 KB entry can claim 20000x20000.
            if (!decodableSize(reader.size(), &error)) {
                image = QImage();
            } else {
                image = reader.read();
                if (image.isNull())
                    error = QStringLiteral("image decode failed: %1")
                                .arg(reader.errorString());
            }
        }

        if (!image.isNull()
            && m_autoTrim.load(std::memory_order_relaxed))
            image = autoTrimBorders(image);

        // Hop back to the service thread to touch the cache and emit.
        QMetaObject::invokeMethod(this, [this, pageIndex, image, error]() {
            deliver(pageIndex, image, error);
        }, Qt::QueuedConnection);
    }));
}

void DecodeService::deliver(int pageIndex, QImage image, QString error)
{
    const auto reserved = m_inFlight.constFind(pageIndex);
    if (reserved != m_inFlight.constEnd()) {
        m_inFlightBytes = std::max<qint64>(0, m_inFlightBytes - reserved.value());
        m_inFlight.erase(m_inFlight.find(pageIndex));
    }

    if (image.isNull()) {
        emit pageFailed(pageIndex, error);
        pumpPending();
        return;
    }

    m_typicalBytes = std::max<qint64>(m_typicalBytes, image.sizeInBytes());
    m_cache.put(pageIndex, image);
    if (m_book)
        m_book->setPageSize(pageIndex, image.size());   // model learns real size
    emit pageReady(pageIndex, image);
    pumpPending();
}

} // namespace ur
