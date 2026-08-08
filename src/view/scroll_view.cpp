#include "view/scroll_view.h"

#include <QApplication>
#include <QGraphicsPixmapItem>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QResizeEvent>
#include <QScrollBar>
#include <algorithm>

#include "decode/decode_service.h"
#include "model/book.h"

namespace ur {

namespace {
constexpr qreal kEstimateAspect = 1.45;   // assumed height/width before decode

// Extra pages kept in pixmap form beyond the prefetch window, so a small
// scroll back and forth doesn't thrash the decoder.
constexpr int kRetainMargin = 2;
}

ScrollView::ScrollView(QWidget* parent)
    : ReaderView(parent)
{
    setScene(&m_scene);
    setAlignment(Qt::AlignTop | Qt::AlignHCenter);
    // Scroll mode keeps the identity transform and scales the page items
    // themselves, so scene coordinates equal on-screen pixels.

    // Drag is the primary input for a webtoon; a scrollbar is the only cue
    // that the chapter continues past the viewport, so unlike paged mode we
    // want one.
    setDragMode(QGraphicsView::ScrollHandDrag);
    setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);

    m_snapTimer.setSingleShot(true);
    m_snapTimer.setInterval(120);   // idle-settle window after the last scroll
    connect(&m_snapTimer, &QTimer::timeout, this, &ScrollView::settleSnap);
}

ScrollView::~ScrollView()
{
    // Destroying a QGraphicsScene makes its view reset the scrollbar, which
    // re-enters scrollContentsBy — after this object's own members are gone,
    // and with the decoder still able to answer a prefetch request with a
    // cached page that would be written into a freed scene item. Unhook
    // everything and drop the scene now, while we are still whole.
    m_tearingDown = true;
    if (m_decoder)
        disconnect(m_decoder, nullptr, this, nullptr);
    m_snapTimer.stop();
    setScene(nullptr);
}

void ScrollView::setSnap(bool on)
{
    if (m_snap == on)
        return;
    m_snap = on;
    if (m_snap)
        m_snapTimer.start();        // settle to the nearest page right away
    else
        m_snapTimer.stop();
}

void ScrollView::setPageGap(int gap)
{
    const qreal g = std::max(0, gap);   // integral values — exact compare is fine
    if (m_pageGap == g)
        return;
    m_pageGap = g;
    reflowKeepingAnchor();
}

qreal ScrollView::displayWidth() const
{
    const int w = viewport()->width();
    return w > 0 ? qreal(w) : 800.0;
}

void ScrollView::setBook(Book* book, DecodeService* decoder)
{
    m_book = book;
    m_decoder = decoder;
    m_scene.clear();
    m_items.clear();
    m_rendered.clear();
    m_top.clear();
    m_focusPage = -1;
    if (!m_book)
        return;
    if (m_decoder) {
        connect(m_decoder, &DecodeService::pageReady,
                this, &ScrollView::onPageReady, Qt::UniqueConnection);
        connect(m_decoder, &DecodeService::pageFailed,
                this, &ScrollView::onPageFailed, Qt::UniqueConnection);
    }

    const int n = m_book->pageCount();
    m_items.reserve(n);
    m_rendered.resize(n);
    m_top.resize(n);
    for (int i = 0; i < n; ++i)
        m_items.append(m_scene.addPixmap(QPixmap()));

    rebuildLayout();
    refreshVisibleWindow();
}

QSize ScrollView::layoutSizeFor(int pageIndex) const
{
    // The size the layout reserves for a page must not depend on whether its
    // pixmap is currently resident, or releasing an off-screen page would
    // resize the stack under the reader. Remembered render size first, then
    // whatever the model learned from a probe or an earlier decode.
    if (pageIndex >= 0 && pageIndex < m_rendered.size()
        && !m_rendered[pageIndex].isEmpty())
        return m_rendered[pageIndex];
    if (m_book && pageIndex >= 0 && pageIndex < m_book->pageCount()) {
        const Page& p = m_book->page(pageIndex);
        if (p.sizeKnown && !p.pixelSize.isEmpty())
            return p.pixelSize;
    }
    return {};
}

void ScrollView::rebuildLayout()
{
    const qreal dw = displayWidth();
    qreal y = 0;
    for (int i = 0; i < m_items.size(); ++i) {
        QGraphicsPixmapItem* item = m_items[i];
        const QSize known = layoutSizeFor(i);
        qreal height;
        if (known.width() > 0 && known.height() > 0) {
            const qreal scale = dw / known.width();
            item->setScale(scale);
            height = known.height() * scale;
        } else {
            item->setScale(1.0);
            height = dw * kEstimateAspect;   // estimate until the page decodes
        }
        item->setPos(0, y);
        m_top[i] = y;
        y += height + m_pageGap;
    }
    m_scene.setSceneRect(0, 0, dw, std::max<qreal>(y, 1.0));
}

void ScrollView::reflowKeepingAnchor()
{
    // A page decoding above the viewport changes the heights of everything
    // before the reader's position — without correction the whole stack
    // shifts under them. Anchor on the current page's top edge, reflow, then
    // restore the same offset into that page.
    const int   anchor = currentPage();
    const qreal offsetBefore =
        m_top.isEmpty() ? 0.0 : mapToScene(0, 0).y() - m_top[anchor];

    rebuildLayout();

    if (m_top.isEmpty())
        return;
    const qreal target = m_top[anchor] + std::max<qreal>(0.0, offsetBefore);
    // Identity transform: scene y == scrollbar value (sceneRect starts at 0).
    m_suppressSnap = true;            // a correction is not user scrolling
    verticalScrollBar()->setValue(qRound(target));
    m_suppressSnap = false;
}

void ScrollView::setPagePixmap(int pageIndex, const QPixmap& pm)
{
    m_items[pageIndex]->setPixmap(pm);
    if (!pm.isNull())
        m_rendered[pageIndex] = pm.size();
}

void ScrollView::onPageReady(int pageIndex, const QImage& image)
{
    if (pageIndex < 0 || pageIndex >= m_items.size())
        return;
    setPagePixmap(pageIndex, QPixmap::fromImage(image));
    reflowKeepingAnchor();
}

void ScrollView::onPageFailed(int pageIndex, const QString& error)
{
    if (pageIndex < 0 || pageIndex >= m_items.size())
        return;
    if (!m_items[pageIndex]->pixmap().isNull())
        return;   // keep whatever already rendered
    setPagePixmap(pageIndex,
                  QPixmap::fromImage(errorPlaceholder(pageIndex, error)));
    reflowKeepingAnchor();
}

void ScrollView::refreshVisibleWindow()
{
    if (!m_decoder || m_items.isEmpty())
        return;
    const int centre = currentPage();
    m_focusPage = centre;
    m_decoder->setFocus(centre, m_prefetchAhead, m_prefetchBehind);
    releaseOutsideWindow(centre);
}

void ScrollView::releaseOutsideWindow(int centrePage)
{
    const int lo = centrePage - m_prefetchBehind - kRetainMargin;
    const int hi = centrePage + m_prefetchAhead + kRetainMargin;
    for (int i = 0; i < m_items.size(); ++i) {
        if (i >= lo && i <= hi)
            continue;
        if (!m_items[i]->pixmap().isNull())
            m_items[i]->setPixmap(QPixmap());   // m_rendered keeps the layout
    }
}

int ScrollView::currentPage() const
{
    if (m_top.isEmpty())
        return 0;
    const qreal topY = mapToScene(0, 0).y();
    int page = 0;
    for (int i = 0; i < m_top.size(); ++i) {
        if (m_top[i] <= topY)
            page = i;
        else
            break;
    }
    return page;
}

void ScrollView::goToPage(int pageIndex)
{
    if (pageIndex < 0 || pageIndex >= m_top.size())
        return;
    centerOn(displayWidth() / 2.0,
             m_top[pageIndex] + viewport()->height() / 2.0);
    refreshVisibleWindow();
}

void ScrollView::advance(int delta)
{
    stepViewport(delta);
}

void ScrollView::scrollContentsBy(int dx, int dy)
{
    if (m_tearingDown)
        return;
    ReaderView::scrollContentsBy(dx, dy);
    const int page = currentPage();
    emit pageChanged(page);
    // Wheel and drag scrolling move the reader without going through
    // goToPage(), so this is the only place that notices they left the
    // prefetch window. Guarded on the page actually changing: refreshing can
    // reflow, which scrolls, which lands back here.
    if (page != m_focusPage)
        refreshVisibleWindow();
    // Restart the settle timer on every scroll so we only snap when the user
    // (or a programmatic jump) actually stops moving the viewport.
    if (m_snap && !m_suppressSnap)
        m_snapTimer.start();
}

void ScrollView::settleSnap()
{
    if (!m_snap || m_top.isEmpty())
        return;
    const qreal topY = mapToScene(0, 0).y();
    int   best = 0;
    qreal bestDist = std::abs(m_top[0] - topY);
    for (int i = 1; i < m_top.size(); ++i) {
        const qreal d = std::abs(m_top[i] - topY);
        if (d < bestDist) {
            bestDist = d;
            best = i;
        }
    }
    if (bestDist < 1.0)
        return;                       // already aligned, nothing to do
    m_suppressSnap = true;            // don't re-arm from our own scroll
    centerOn(displayWidth() / 2.0,
             m_top[best] + viewport()->height() / 2.0);
    m_suppressSnap = false;
}

void ScrollView::stepViewport(int dir)
{
    QScrollBar* bar = verticalScrollBar();
    // Forward at the bottom = "next past the last page" — same end-of-book
    // affordance as paged mode instead of silently doing nothing.
    if (dir > 0 && bar->value() >= bar->maximum()) {
        emit reachedEnd();
        return;
    }
    const int jump = static_cast<int>(0.9 * viewport()->height());
    bar->setValue(bar->value() + dir * jump);
    refreshVisibleWindow();
}

void ScrollView::mousePressEvent(QMouseEvent* event)
{
    if (event->button() == Qt::LeftButton) {
        // Remember where the press landed and let QGraphicsView start a hand
        // drag. Whether this was a click or a drag is only knowable on
        // release; deciding at press time is what made drag-to-scroll — the
        // primary input for a webtoon — impossible.
        m_pressPos = event->pos();
        m_pressValid = true;
    }
    ReaderView::mousePressEvent(event);
}

void ScrollView::mouseReleaseEvent(QMouseEvent* event)
{
    ReaderView::mouseReleaseEvent(event);
    if (event->button() != Qt::LeftButton || !m_pressValid)
        return;
    m_pressValid = false;
    if ((event->pos() - m_pressPos).manhattanLength()
        > QApplication::startDragDistance())
        return;                       // that was a drag, and it already scrolled
    // Strict 2-zone, mapped to reading order: forward scrolls down.
    stepViewport(clickStep(m_pressPos));
}

void ScrollView::keyPressEvent(QKeyEvent* event)
{
    switch (event->key()) {
    case Qt::Key_Space:
    case Qt::Key_PageDown:
        stepViewport(+1);
        return;
    case Qt::Key_Backspace:
    case Qt::Key_PageUp:
        stepViewport(-1);
        return;
    case Qt::Key_Home:
        goToPage(0);
        return;
    case Qt::Key_End:
        goToPage(static_cast<int>(m_top.size()) - 1);
        return;
    default:
        ReaderView::keyPressEvent(event);
    }
}

void ScrollView::resizeEvent(QResizeEvent* event)
{
    const int keep = currentPage();
    ReaderView::resizeEvent(event);
    rebuildLayout();
    goToPage(keep);
}

} // namespace ur
