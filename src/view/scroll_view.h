#pragma once

#include <QGraphicsScene>
#include <QPoint>
#include <QSize>
#include <QTimer>
#include <QVector>

#include <QPointer>

#include "view/reader_view.h"

QT_BEGIN_NAMESPACE
class QGraphicsPixmapItem;
QT_END_NAMESPACE

namespace ur {

// Continuous vertical-scroll (webtoon) reading. Every page is an item in a
// tall scene, each scaled to the viewport width. Heights are estimated until
// a page decodes, then the stack reflows with the real size.
//
// Only pages near the viewport hold a pixmap. The scene item for a page is
// permanent (it defines the layout) but its image is released once the reader
// has moved away — otherwise every page ever visited stays in memory for the
// life of the process, and the decode cache's budget means nothing because the
// pixmaps are a second, unbounded owner of the same pages.
//
// MODULE: view widgets.
class ScrollView : public ReaderView {
    Q_OBJECT
public:
    explicit ScrollView(QWidget* parent = nullptr);
    ~ScrollView() override;

    void setBook(Book* book, DecodeService* decoder) override;
    void goToPage(int pageIndex) override;
    int  currentPage() const override;          // top-most visible page
    void advance(int delta) override;

    void setSnap(bool on);                        // free-scroll default
    void setPageGap(int gap);                     // px between stacked pages

protected:
    void mousePressEvent(QMouseEvent*) override;   // click pages, drag scrolls
    void mouseReleaseEvent(QMouseEvent*) override;
    void keyPressEvent(QKeyEvent*) override;     // Space = ~90% jump
    void resizeEvent(QResizeEvent*) override;
    void scrollContentsBy(int dx, int dy) override;

private slots:
    void onPageReady(int pageIndex, const QImage& image);
    void onPageFailed(int pageIndex, const QString& error);

private:
    void  rebuildLayout();           // recompute item scales and y-positions
    void  reflowKeepingAnchor();     // rebuildLayout without moving the reader
    void  refreshVisibleWindow();    // prefetch around the viewport
    void  releaseOutsideWindow(int centrePage);   // free far-away pixmaps
    void  setPagePixmap(int pageIndex, const QPixmap& pm);
    QSize layoutSizeFor(int pageIndex) const;     // size the layout reserves
    void  stepViewport(int dir);     // shared forward/back ~90% viewport jump
    void  settleSnap();              // align to nearest page top when idle
    qreal displayWidth() const;

    Book*                   m_book = nullptr;
    // Guarded: a view is a child widget and can outlive the service that owns
    // its decode threads, and its teardown re-enters this class.
    QPointer<DecodeService> m_decoder;

    QGraphicsScene                m_scene;
    QVector<QGraphicsPixmapItem*> m_items;   // one per page
    QVector<QSize>                m_rendered;// last known pixmap size per page
    QVector<qreal>                m_top;     // scene-y of each page's top
    qreal                         m_pageGap = 8.0;
    bool                          m_snap = false;
    QTimer                        m_snapTimer;
    bool                          m_suppressSnap = false;   // re-entry guard
    int                           m_focusPage = -1;         // last prefetch centre
    bool                          m_tearingDown = false;
    QPoint                        m_pressPos;               // click-vs-drag test
    bool                          m_pressValid = false;
};

} // namespace ur
