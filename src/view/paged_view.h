#pragma once

#include <QGraphicsScene>
#include <QHash>
#include <QPoint>
#include <QPointF>
#include <QVector>

#include <QPointer>

#include "view/reader_view.h"

QT_BEGIN_NAMESPACE
class QGraphicsPixmapItem;
QT_END_NAMESPACE

namespace ur {

// Single-page and double-page-spread reading.
//
// Pages are grouped into "units" of one or two page indices, accounting for
// double-page mode, cover-alone, pair-offset, and per-page spread overrides.
// The current unit is what's on screen; navigation moves between units.
//
// MODULE: view widgets.
class PagedView : public ReaderView {
    Q_OBJECT
public:
    explicit PagedView(QWidget* parent = nullptr);
    ~PagedView() override;

    void setBook(Book* book, DecodeService* decoder) override;
    void goToPage(int pageIndex) override;
    int  currentPage() const override;
    int  currentPageEnd() const override;   // last page of the current unit
    void advance(int delta) override;

    void setDirection(ReadingDirection dir) override;
    void setFitMode(FitMode fit) override;

    void setDoublePage(bool on);
    void setCoverAlone(bool on);    // first page unpaired in double-page mode
    void setPairOffset(int offset); // nudge to fix misaligned spreads
    void setPageGap(int gap);       // px between the two pages of a spread
    bool doublePage() const { return m_doublePage; }

    // Regroups units after external spread-override changes (e.g. the user
    // cycling a per-page override), keeping the current page on screen.
    void refreshUnits();

    // Session zoom on top of the fit scale. Never persisted; drag pans while
    // zoomed in (click-paging resumes at 1:1). See DESIGN.md "Zoom & pan".
    void zoomBy(qreal factor, bool underMouse = false);
    void resetZoom();

protected:
    void mousePressEvent(QMouseEvent*) override;   // strict 2-zone paging
    void mouseReleaseEvent(QMouseEvent*) override;
    void keyPressEvent(QKeyEvent*) override;
    void wheelEvent(QWheelEvent*) override;        // Ctrl+wheel zooms
    void resizeEvent(QResizeEvent*) override;
    void scrollContentsBy(int dx, int dy) override;   // tracks pan while zoomed

private slots:
    void onPageReady(int pageIndex, const QImage& image);
    void onPageFailed(int pageIndex, const QString& error);

private:
    void rebuildUnits();                       // recompute spread grouping
    // Re-pairs if a page's decoded size disagrees with the spread assumption
    // the current grouping was built on.
    void reconcileSpread(int pageIndex);
    void showCurrentUnit();                    // request pages + render
    void layoutItems();                        // position the 1-2 page items
    void applyFit();
    void updateDragMode();                     // hand-drag pan while zoomed
    void step(int delta);                      // move by delta units
    int  unitIndexForPage(int pageIndex) const;

    Book*                   m_book = nullptr;
    // Guarded: a view is a child widget and can outlive the service that owns
    // its decode threads, and its teardown re-enters this class.
    QPointer<DecodeService> m_decoder;

    QGraphicsScene        m_scene;
    QVector<QVector<int>> m_units;              // each unit = 1 or 2 page indices
    // treatAsSpread() per page at the time m_units was built. Page sizes are
    // learned lazily (a probe samples a few, decoding fills in the rest), so
    // the grouping has to be checked against what we later find out.
    QVector<bool>         m_spreadAtBuild;
    int                   m_currentUnit = 0;
    // The page the reader actually asked for, as opposed to whichever page
    // happens to lead its unit. Re-pairing must return them to *this* page:
    // discovering that page 8 is a spread and then leaving them on page 7 is
    // the same bug in a different place.
    int                   m_targetPage = 0;
    QHash<int, QGraphicsPixmapItem*> m_items;   // page index -> item, current unit

    bool  m_doublePage = false;
    bool  m_coverAlone = true;
    int   m_pairOffset = 0;
    int   m_pageGap = 8;
    qreal m_zoom = 1.0;      // per-session, multiplies the fit scale

    bool   m_anchorBottom = false;   // paging backwards lands on the page foot
    QPointF m_panAnchor;             // relative pan carried across page turns
    bool   m_hasPanAnchor = false;
    bool   m_applyingFit = false;    // re-entry guard for the pan tracking
    bool   m_tearingDown = false;
    QPoint m_pressPos;               // click-vs-drag test
    bool   m_pressValid = false;
};

} // namespace ur
