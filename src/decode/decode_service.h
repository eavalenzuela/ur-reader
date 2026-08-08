#pragma once

#include <QObject>
#include <QHash>
#include <QImage>
#include <QList>
#include <QString>
#include <QThreadPool>
#include <atomic>
#include "decode/page_cache.h"

namespace ur {

class Book;

// Asynchronous page decode + caching. Pages are read from the archive and
// decoded on a QThreadPool; results are delivered via pageReady on the
// caller's thread. Holds the PageCache and a prefetch window.
//
// MODULE: decode/cache service.
class DecodeService : public QObject {
    Q_OBJECT
public:
    DecodeService(Book* book, qint64 cacheBudgetBytes, QObject* parent = nullptr);
    ~DecodeService() override;

    // Requests a page. A cache hit emits pageReady promptly; a miss schedules
    // a background decode.
    void request(int pageIndex);

    // Sets the page the user is on; the service prefetches a window of
    // neighbouring pages in reading order and lets the cache evict the rest.
    void setFocus(int pageIndex, int aheadCount, int behindCount);

    // Toggles auto-trim of uniform border whitespace on decoded pages.
    // Atomic so worker threads read the latest value; flipping clears the
    // cache because cached images carry the previous trim state.
    void setAutoTrim(bool on);
    bool autoTrim() const { return m_autoTrim.load(std::memory_order_relaxed); }

signals:
    void pageReady(int pageIndex, QImage image);
    void pageFailed(int pageIndex, QString error);

private:
    // Admits a decode if the in-flight budget allows, else queues it. The
    // cache only accounts for images it has already been *given*; the bytes
    // between "worker started" and "deliver()" are invisible to it, and with
    // one worker per core a fan-out of prefetches can hold several times the
    // whole budget in decoded-but-undelivered pages. This is where that is
    // bounded.
    void admit(int pageIndex);
    void pumpPending();               // start whatever now fits
    qint64 estimatedBytes(int pageIndex) const;

    // Schedules a background decode for a page not already cached/in-flight.
    void enqueueDecode(int pageIndex, qint64 estimate);

    // Runs on the service thread (queued from a worker) when a decode ends:
    // updates the cache, feeds the size back to the Book, emits the result.
    void deliver(int pageIndex, QImage image, QString error);

    Book*               m_book;
    PageCache           m_cache;        // touched only on the service thread
    QThreadPool         m_pool;         // background decode workers
    QHash<int, qint64>  m_inFlight;     // page -> bytes reserved for its decode
    qint64              m_inFlightBytes = 0;
    qint64              m_inFlightBudget = 0;
    qint64              m_typicalBytes = 0;   // largest page seen; see estimatedBytes
    QList<int>          m_pending;      // admitted-later, in request order
    std::atomic<bool>   m_autoTrim{false};
};

} // namespace ur
