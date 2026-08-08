#include "view/paged_view.h"

#include <QApplication>
#include <QGraphicsPixmapItem>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QResizeEvent>
#include <QWheelEvent>
#include <algorithm>
#include <cmath>

#include "decode/decode_service.h"
#include "model/book.h"

namespace ur {

namespace {
constexpr qreal kMinZoom = 0.25;
constexpr qreal kMaxZoom = 8.0;
constexpr qreal kZoomKeyStep = 1.25;   // per +/- key press
} // namespace

PagedView::PagedView(QWidget* parent)
    : ReaderView(parent)
{
    setScene(&m_scene);
}

PagedView::~PagedView()
{
    // Same teardown hazard as ScrollView: ~QGraphicsScene resets the view's
    // scrollbars, which re-enters this object after its members are gone.
    m_tearingDown = true;
    if (m_decoder)
        disconnect(m_decoder, nullptr, this, nullptr);
    setScene(nullptr);
}

void PagedView::setBook(Book* book, DecodeService* decoder)
{
    m_book = book;
    m_decoder = decoder;
    if (m_decoder) {
        connect(m_decoder, &DecodeService::pageReady,
                this, &PagedView::onPageReady, Qt::UniqueConnection);
        connect(m_decoder, &DecodeService::pageFailed,
                this, &PagedView::onPageFailed, Qt::UniqueConnection);
    }
    rebuildUnits();
    m_currentUnit = 0;
    m_targetPage = 0;
    showCurrentUnit();
}

void PagedView::rebuildUnits()
{
    m_units.clear();
    m_spreadAtBuild.clear();
    if (!m_book)
        return;
    const int n = m_book->pageCount();

    m_spreadAtBuild.resize(n);
    for (int p = 0; p < n; ++p)
        m_spreadAtBuild[p] = m_book->page(p).treatAsSpread();

    if (!m_doublePage) {
        for (int p = 0; p < n; ++p)
            m_units.append(QVector<int>{p});
        return;
    }

    // Lead singletons: the cover (if cover-alone) plus any manual pair-offset.
    int singletons = std::max(0, (m_coverAlone ? 1 : 0) + m_pairOffset);
    int p = 0;
    while (p < n) {
        if (singletons > 0) {
            m_units.append(QVector<int>{p});
            ++p;
            --singletons;
        } else if (m_book->page(p).treatAsSpread()) {
            m_units.append(QVector<int>{p});            // wide page stands alone
            ++p;
        } else if (p + 1 < n && !m_book->page(p + 1).treatAsSpread()) {
            m_units.append(QVector<int>{p, p + 1});     // a normal pair
            p += 2;
        } else {
            m_units.append(QVector<int>{p});
            ++p;
        }
    }
}

int PagedView::unitIndexForPage(int pageIndex) const
{
    for (int i = 0; i < m_units.size(); ++i) {
        if (m_units[i].contains(pageIndex))
            return i;
    }
    return 0;
}

void PagedView::showCurrentUnit()
{
    m_scene.clear();
    m_items.clear();
    if (!m_book || m_units.isEmpty())
        return;
    m_currentUnit = std::clamp(m_currentUnit, 0, static_cast<int>(m_units.size()) - 1);

    const QVector<int>& unit = m_units[m_currentUnit];
    for (int page : unit)
        m_items.insert(page, m_scene.addPixmap(QPixmap()));

    layoutItems();
    applyFit();

    if (m_decoder) {
        for (int page : unit)
            m_decoder->request(page);
        m_decoder->setFocus(unit.first(), m_prefetchAhead, m_prefetchBehind);
    }
    emit pageChanged(unit.first());
}

void PagedView::onPageReady(int pageIndex, const QImage& image)
{
    // Reaching here means the page's real dimensions are now in the model,
    // whether or not this page is the one on screen — so a prefetched page
    // can correct the pairing before the reader ever gets to it.
    auto it = m_items.find(pageIndex);
    if (it != m_items.end()) {
        it.value()->setPixmap(QPixmap::fromImage(image));
        layoutItems();
        applyFit();
    }
    reconcileSpread(pageIndex);
}

void PagedView::reconcileSpread(int pageIndex)
{
    if (!m_doublePage || !m_book)
        return;
    if (pageIndex < 0 || pageIndex >= m_spreadAtBuild.size())
        return;
    if (m_book->page(pageIndex).treatAsSpread() == m_spreadAtBuild[pageIndex])
        return;
    // A wide page discovered after the fact would otherwise stay mispaired
    // for the whole session: the units were grouped from whatever sizes were
    // known at setBook() time, and on a resumed book that is none of them.
    refreshUnits();
}

void PagedView::onPageFailed(int pageIndex, const QString& error)
{
    auto it = m_items.find(pageIndex);
    if (it == m_items.end())
        return;   // page is not part of the spread currently on screen
    it.value()->setPixmap(QPixmap::fromImage(errorPlaceholder(pageIndex, error)));
    layoutItems();
    applyFit();
}

void PagedView::layoutItems()
{
    if (m_units.isEmpty() || m_items.isEmpty())
        return;
    QVector<int> order = m_units[m_currentUnit];

    // Place pages left-to-right on screen; RTL puts the later page on the left.
    if (m_direction == ReadingDirection::RightToLeft && order.size() == 2)
        std::swap(order[0], order[1]);

    qreal maxHeight = 0;
    for (int page : order) {
        if (auto* item = m_items.value(page))
            maxHeight = std::max(maxHeight, qreal(item->pixmap().height()));
    }

    qreal x = 0;
    for (int page : order) {
        auto* item = m_items.value(page);
        if (!item)
            continue;
        const qreal h = item->pixmap().height();
        item->setPos(x, (maxHeight - h) / 2.0);   // vertically centred
        x += item->pixmap().width() + m_pageGap;
    }
    m_scene.setSceneRect(m_scene.itemsBoundingRect());
}

void PagedView::applyFit()
{
    const QRectF content = m_scene.itemsBoundingRect();
    if (content.isEmpty())
        return;
    m_scene.setSceneRect(content);
    resetTransform();

    const qreal vw = viewport()->width();
    const qreal vh = viewport()->height();
    if (vw <= 0 || vh <= 0)
        return;

    const qreal sWidth  = vw / content.width();
    const qreal sHeight = vh / content.height();
    const qreal sWhole  = std::min(sWidth, sHeight);

    qreal s = 1.0;
    switch (m_fit) {
    case FitMode::Original: s = 1.0;     break;
    case FitMode::Width:    s = sWidth;  break;
    case FitMode::Height:   s = sHeight; break;
    case FitMode::Whole:    s = sWhole;  break;
    case FitMode::Smart:
        // Whole, unless the spread is much taller than the viewport aspect.
        s = (content.height() / content.width() > 1.5 * (vh / vw)) ? sWidth
                                                                   : sWhole;
        break;
    }
    s *= m_zoom;   // session zoom rides on top of the fit scale
    scale(s, s);

    // Where the fitted page lands vertically. Fit-width and 1:1 deliberately
    // make the page taller than the viewport, so centring drops the reader
    // into the middle of every page — they would have to scroll up to panel
    // one on every single turn. Land on the edge they are reading towards.
    const qreal visibleH = vh / s;
    qreal cx = content.center().x();
    qreal cy = content.center().y();
    if (m_hasPanAnchor && m_zoom > 1.001) {
        // Carry the pan across a page turn instead of snapping back to centre.
        cx = content.left() + m_panAnchor.x() * content.width();
        cy = content.top() + m_panAnchor.y() * content.height();
    } else if (content.height() > visibleH) {
        cy = m_anchorBottom ? content.bottom() - visibleH / 2.0
                            : content.top() + visibleH / 2.0;
    }

    m_applyingFit = true;
    centerOn(cx, cy);
    m_applyingFit = false;
}

void PagedView::scrollContentsBy(int dx, int dy)
{
    if (m_tearingDown)
        return;
    ReaderView::scrollContentsBy(dx, dy);
    if (m_applyingFit || m_zoom <= 1.001)
        return;
    // Panning while zoomed redefines where the reader is looking; remember it
    // relatively so the next page opens at the same place on the page.
    const QRectF content = m_scene.itemsBoundingRect();
    if (content.isEmpty())
        return;
    const QPointF c = mapToScene(viewport()->rect().center());
    m_panAnchor = QPointF((c.x() - content.left()) / content.width(),
                          (c.y() - content.top()) / content.height());
    m_hasPanAnchor = true;
}

void PagedView::zoomBy(qreal factor, bool underMouse)
{
    const qreal target = std::clamp(m_zoom * factor, kMinZoom, kMaxZoom);
    if (qFuzzyCompare(target, m_zoom))
        return;
    const qreal apply = target / m_zoom;
    m_zoom = target;

    // Zoom around the cursor for wheel zoom, the view centre for key zoom.
    setTransformationAnchor(underMouse ? QGraphicsView::AnchorUnderMouse
                                       : QGraphicsView::AnchorViewCenter);
    scale(apply, apply);
    setTransformationAnchor(QGraphicsView::AnchorViewCenter);
    updateDragMode();
}

void PagedView::resetZoom()
{
    if (qFuzzyCompare(m_zoom, 1.0))
        return;
    m_zoom = 1.0;
    m_hasPanAnchor = false;
    applyFit();
    updateDragMode();
}

void PagedView::updateDragMode()
{
    // While zoomed in, left-drag pans the page; at 1:1 every click pages.
    setDragMode(m_zoom > 1.001 ? QGraphicsView::ScrollHandDrag
                               : QGraphicsView::NoDrag);
}

void PagedView::step(int delta)
{
    if (m_units.isEmpty())
        return;
    // Reading backwards means arriving at the bottom of the previous page,
    // where the previous panel is — not at its top.
    m_anchorBottom = delta < 0;
    const int target = m_currentUnit + delta;
    if (target >= m_units.size()) {
        emit reachedEnd();
        return;
    }
    if (target < 0)
        return;
    m_currentUnit = target;
    m_targetPage = m_units[target].first();
    showCurrentUnit();
}

void PagedView::goToPage(int pageIndex)
{
    m_anchorBottom = false;
    m_targetPage = pageIndex;
    m_currentUnit = unitIndexForPage(pageIndex);
    showCurrentUnit();
}

int PagedView::currentPage() const
{
    if (m_units.isEmpty())
        return 0;
    const int idx = std::clamp(m_currentUnit, 0, static_cast<int>(m_units.size()) - 1);
    return m_units[idx].first();
}

void PagedView::advance(int delta)
{
    step(delta);
}

int PagedView::currentPageEnd() const
{
    if (m_units.isEmpty())
        return 0;
    const int idx = std::clamp(m_currentUnit, 0, static_cast<int>(m_units.size()) - 1);
    return m_units[idx].last();
}

void PagedView::setDirection(ReadingDirection dir)
{
    ReaderView::setDirection(dir);
    layoutItems();
    applyFit();
}

void PagedView::setFitMode(FitMode fit)
{
    ReaderView::setFitMode(fit);
    applyFit();
}

void PagedView::refreshUnits()
{
    const int anchor = m_book
        ? std::clamp(m_targetPage, 0, std::max(0, m_book->pageCount() - 1))
        : currentPage();
    rebuildUnits();
    m_currentUnit = unitIndexForPage(anchor);
    showCurrentUnit();
}

void PagedView::setDoublePage(bool on)
{
    if (m_doublePage == on)
        return;
    m_doublePage = on;
    refreshUnits();
}

void PagedView::setCoverAlone(bool on)
{
    if (m_coverAlone == on)
        return;
    m_coverAlone = on;
    refreshUnits();
}

void PagedView::setPairOffset(int offset)
{
    if (m_pairOffset == offset)
        return;
    m_pairOffset = offset;
    refreshUnits();
}

void PagedView::setPageGap(int gap)
{
    gap = std::max(0, gap);
    if (m_pageGap == gap)
        return;
    m_pageGap = gap;
    layoutItems();
    applyFit();
}

void PagedView::mousePressEvent(QMouseEvent* event)
{
    // Whether a press is a page-turn or the start of a pan is only knowable
    // on release. Deciding at press time meant click-paging simply stopped
    // working the moment you zoomed in, with `0` the only way back.
    if (event->button() == Qt::LeftButton) {
        m_pressPos = event->pos();
        m_pressValid = true;
    }
    ReaderView::mousePressEvent(event);
}

void PagedView::mouseReleaseEvent(QMouseEvent* event)
{
    ReaderView::mouseReleaseEvent(event);
    if (event->button() != Qt::LeftButton || !m_pressValid)
        return;
    m_pressValid = false;
    if ((event->pos() - m_pressPos).manhattanLength()
        > QApplication::startDragDistance())
        return;                       // that was a pan, not a page turn
    step(clickStep(m_pressPos));
}

void PagedView::wheelEvent(QWheelEvent* event)
{
    if (event->modifiers() & Qt::ControlModifier) {
        // Smooth exponential zoom; 120 units (one notch) ≈ ×1.2.
        zoomBy(std::pow(1.0015, event->angleDelta().y()), /*underMouse=*/true);
        event->accept();
        return;
    }
    ReaderView::wheelEvent(event);
}

void PagedView::keyPressEvent(QKeyEvent* event)
{
    switch (event->key()) {
    case Qt::Key_Space:
    case Qt::Key_PageDown:
        step(+1);
        return;
    case Qt::Key_Backspace:
    case Qt::Key_PageUp:
        step(-1);
        return;
    case Qt::Key_Plus:
    case Qt::Key_Equal:
        zoomBy(kZoomKeyStep);
        return;
    case Qt::Key_Minus:
        zoomBy(1.0 / kZoomKeyStep);
        return;
    case Qt::Key_0:
        resetZoom();
        return;
    case Qt::Key_Right:
        step(m_direction == ReadingDirection::RightToLeft ? -1 : +1);
        return;
    case Qt::Key_Left:
        step(m_direction == ReadingDirection::RightToLeft ? +1 : -1);
        return;
    case Qt::Key_Home:
        m_currentUnit = 0;
        m_targetPage = m_units.isEmpty() ? 0 : m_units.first().first();
        showCurrentUnit();
        return;
    case Qt::Key_End:
        m_currentUnit = static_cast<int>(m_units.size()) - 1;
        m_targetPage = m_units.isEmpty() ? 0 : m_units.last().first();
        showCurrentUnit();
        return;
    default:
        ReaderView::keyPressEvent(event);
    }
}

void PagedView::resizeEvent(QResizeEvent* event)
{
    ReaderView::resizeEvent(event);
    applyFit();
}

} // namespace ur
