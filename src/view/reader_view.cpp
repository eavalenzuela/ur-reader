#include "view/reader_view.h"

#include <QFont>
#include <QPainter>
#include <algorithm>

namespace ur {

ReaderView::ReaderView(QWidget* parent)
    : QGraphicsView(parent)
{
    setFrameShape(QFrame::NoFrame);
    setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    setTransformationAnchor(QGraphicsView::AnchorViewCenter);
    setFocusPolicy(Qt::StrongFocus);
    setRenderHint(QPainter::SmoothPixmapTransform, true);
    setRenderHint(QPainter::Antialiasing, true);
}

ReaderView::~ReaderView() = default;

void ReaderView::setDirection(ReadingDirection dir)
{
    m_direction = dir;
}

void ReaderView::setFitMode(FitMode fit)
{
    m_fit = fit;
}

void ReaderView::setPrefetch(int aheadCount, int behindCount)
{
    m_prefetchAhead  = std::max(0, aheadCount);
    m_prefetchBehind = std::max(0, behindCount);
}

QImage ReaderView::errorPlaceholder(int pageIndex, const QString& error)
{
    // A normal portrait-page canvas so the placeholder lays out like the page
    // it replaces (spread pairing, scroll heights, fit modes all keep working).
    QImage img(600, 850, QImage::Format_RGB32);
    img.fill(QColor(50, 50, 50));

    QPainter p(&img);
    p.setPen(QColor(180, 180, 180));
    QFont font = p.font();
    font.setPointSize(16);
    p.setFont(font);

    const QString text = QStringLiteral("Page %1\ncould not be decoded\n\n%2")
                             .arg(pageIndex + 1)
                             .arg(error.isEmpty()
                                      ? QStringLiteral("unknown error")
                                      : error);
    p.drawText(img.rect().adjusted(24, 24, -24, -24),
               Qt::AlignCenter | Qt::TextWordWrap, text);
    return img;
}

int ReaderView::clickStep(const QPoint& pos) const
{
    const bool leftHalf = pos.x() < viewport()->width() / 2;

    // Zones map to *reading order*, not screen sides: in RTL the left side
    // advances. -1 = previous, +1 = next.
    if (m_direction == ReadingDirection::RightToLeft)
        return leftHalf ? +1 : -1;
    return leftHalf ? -1 : +1;
}

} // namespace ur
