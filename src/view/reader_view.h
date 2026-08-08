#pragma once

#include <QGraphicsView>
#include <QImage>
#include <QPoint>
#include "core/types.h"

namespace ur {

class Book;
class DecodeService;

// Common base for the two reading widgets. Both are QGraphicsView-based so
// they share zoom/pan, fit-mode handling, and the strict 2-zone click logic.
//
// MODULE: view widgets.
class ReaderView : public QGraphicsView {
    Q_OBJECT
public:
    explicit ReaderView(QWidget* parent = nullptr);
    ~ReaderView() override;

    virtual void setBook(Book* book, DecodeService* decoder) = 0;
    virtual void goToPage(int pageIndex) = 0;

    // One step in *reading order*: +1 next, -1 previous. A page turn in paged
    // mode, a viewport jump in scroll mode — the same verb the click zones and
    // Space use, exposed so menu entries drive the identical code path.
    virtual void advance(int delta) = 0;
    virtual int  currentPage() const = 0;

    // The last page index currently on screen. Differs from currentPage()
    // only in a double-page spread, where both pages have been read but only
    // the first identifies the position. "Finished the book" has to be judged
    // from this one, or a final unit of [n-2, n-1] never counts as reaching
    // the end.
    virtual int  currentPageEnd() const { return currentPage(); }

    virtual void setDirection(ReadingDirection dir);
    virtual void setFitMode(FitMode fit);

    // Prefetch window fed to DecodeService::setFocus — from AppConfig.
    void setPrefetch(int aheadCount, int behindCount);

signals:
    void pageChanged(int pageIndex);
    void reachedEnd();         // "next" issued past the last page

protected:
    // Maps a click x-position to a step in *reading order* (-1 prev / +1
    // next), honouring direction. Shared by both subclasses — strict 2-zone.
    int clickStep(const QPoint& pos) const;

    // A stand-in page rendered when a decode fails, so a corrupt page shows
    // an explanation instead of a silent blank.
    static QImage errorPlaceholder(int pageIndex, const QString& error);

    ReadingDirection m_direction = ReadingDirection::RightToLeft;
    FitMode          m_fit = FitMode::Smart;
    int              m_prefetchAhead  = 4;
    int              m_prefetchBehind = 2;
};

} // namespace ur
