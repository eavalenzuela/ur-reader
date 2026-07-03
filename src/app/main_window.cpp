#include "app/main_window.h"

#include <QBrush>
#include <QCloseEvent>
#include <QContextMenuEvent>
#include <QDateTime>
#include <QEvent>
#include <QInputDialog>
#include <QKeyEvent>
#include <QLabel>
#include <QMenu>
#include <QResizeEvent>
#include <QSignalBlocker>
#include <QStackedWidget>
#include <QTimer>
#include <QToolBar>
#include <QToolButton>
#include <algorithm>

#include "archive/comic_archive.h"
#include "app/chrome_controller.h"
#include "app/hover_scrubber.h"
#include "app/scrubber_preview.h"
#include "decode/decode_service.h"
#include "decode/thumbnail_service.h"
#include "model/book.h"
#include "session/progress_file.h"
#include "view/paged_view.h"
#include "view/scroll_view.h"

namespace ur {

struct MainWindow::Impl {
    // Declared in dependency order so destruction unwinds safely:
    // decoder (its threads use the book) -> book (refers to archive) -> archive.
    std::unique_ptr<ComicArchive>     archive;
    std::unique_ptr<Book>             book;
    std::unique_ptr<DecodeService>    decoder;
    std::unique_ptr<ThumbnailService> thumbnailer;

    QStackedWidget* stack  = nullptr;
    PagedView*      paged  = nullptr;
    ScrollView*     scroll = nullptr;

    ChromeController* chrome     = nullptr;
    QToolBar*         toolbar    = nullptr;
    QLabel*           pageLabel  = nullptr;
    HoverScrubber*    slider     = nullptr;
    QToolButton*      modeButton = nullptr;
    ScrubberPreview*  preview    = nullptr;
    QLabel*           flash      = nullptr;   // transient overlay message
    QTimer            flashTimer;

    QTimer       saveTimer;
    ProgressData progress;
    AppConfig    config;
    ReadingMode  mode = ReadingMode::Paged;
};

namespace {

const char* fitModeName(FitMode fit)
{
    switch (fit) {
    case FitMode::Width:    return "width";
    case FitMode::Height:   return "height";
    case FitMode::Whole:    return "whole page";
    case FitMode::Original: return "original (1:1)";
    case FitMode::Smart:    return "smart";
    }
    return "?";
}

} // namespace

MainWindow::MainWindow(std::unique_ptr<ComicArchive> archive,
                       Book*                         book,
                       ProgressData                  progress,
                       AppConfig                     config,
                       QWidget*                      parent)
    : QMainWindow(parent)
    , d(std::make_unique<Impl>())
{
    d->archive = std::move(archive);
    d->book.reset(book);
    d->progress = std::move(progress);
    d->config = config;
    d->mode = d->progress.view.mode;

    // Apply persisted per-page spread overrides to the model.
    for (auto it = d->progress.spreadOverrides.constBegin();
         it != d->progress.spreadOverrides.constEnd(); ++it) {
        if (it.key() >= 0 && it.key() < d->book->pageCount())
            d->book->page(it.key()).override = it.value();
    }

    d->decoder = std::make_unique<DecodeService>(d->book.get(),
                                                 d->config.cacheBudgetBytes);
    d->decoder->setAutoTrim(d->progress.view.autoTrim);

    // Thumbnail service for the scrubber preview. Modest budget — at ~160px
    // wide and decoded with QImageReader::setScaledSize, each entry is small
    // enough to keep many cached.
    d->thumbnailer = std::make_unique<ThumbnailService>(
        d->book.get(), /*thumbWidth=*/160, /*cacheBudgetBytes=*/8LL * 1024 * 1024);

    // --- views ---
    d->paged = new PagedView;
    d->scroll = new ScrollView;
    const QBrush background(d->config.backgroundColor);
    d->paged->setBackgroundBrush(background);
    d->scroll->setBackgroundBrush(background);

    d->paged->setDirection(d->progress.view.direction);
    d->paged->setFitMode(d->progress.view.fit);
    d->paged->setCoverAlone(d->progress.view.coverAlone);
    d->paged->setPairOffset(d->progress.view.pairOffset);
    d->paged->setDoublePage(d->progress.view.doublePage);
    d->paged->setPageGap(d->config.pageGap);
    d->paged->setPrefetch(d->config.prefetchAhead, d->config.prefetchBehind);
    d->scroll->setDirection(d->progress.view.direction);
    d->scroll->setSnap(d->progress.view.snap);
    d->scroll->setPageGap(d->config.pageGap);
    d->scroll->setPrefetch(d->config.prefetchAhead, d->config.prefetchBehind);

    d->paged->setBook(d->book.get(), d->decoder.get());
    d->scroll->setBook(d->book.get(), d->decoder.get());

    d->stack = new QStackedWidget;
    d->stack->addWidget(d->paged);
    d->stack->addWidget(d->scroll);
    setCentralWidget(d->stack);

    // --- chrome ---
    d->chrome = new ChromeController(this);
    buildToolBar();
    connect(d->chrome, &ChromeController::chromeVisibilityChanged,
            d->toolbar, &QToolBar::setVisible);
    // The preview rides on top of the toolbar — when chrome hides, drop it
    // too so a stale popup doesn't linger in fullscreen idle.
    connect(d->chrome, &ChromeController::chromeVisibilityChanged, this,
            [this](bool visible) {
                if (!visible)
                    d->preview->hidePreview();
            });

    for (ReaderView* view : {static_cast<ReaderView*>(d->paged),
                             static_cast<ReaderView*>(d->scroll)}) {
        connect(view, &ReaderView::pageChanged,
                this, &MainWindow::onPageChanged);
        connect(view, &ReaderView::reachedEnd, this, [this]() {
            if (sender() == activeView())
                flashMessage(QStringLiteral("End of book"));
        });
        view->viewport()->setMouseTracking(true);
        view->viewport()->installEventFilter(this);
    }

    // --- transient overlay (end-of-book, view-option feedback) ---
    d->flash = new QLabel(this);
    d->flash->setStyleSheet(QStringLiteral(
        "background: rgba(20, 20, 20, 210); color: #eee;"
        "padding: 6px 16px; border-radius: 6px; font-size: 14px;"));
    d->flash->setAttribute(Qt::WA_TransparentForMouseEvents);
    d->flash->hide();
    d->flashTimer.setSingleShot(true);
    d->flashTimer.setInterval(1400);
    connect(&d->flashTimer, &QTimer::timeout, d->flash, &QLabel::hide);

    // --- debounced progress save ---
    d->saveTimer.setSingleShot(true);
    d->saveTimer.setInterval(800);
    connect(&d->saveTimer, &QTimer::timeout, this, [this]() {
        d->progress.progress.lastRead = QDateTime::currentDateTimeUtc();
        ProgressFile::save(d->progress);
    });

    // --- initial mode + page ---
    d->stack->setCurrentWidget(d->mode == ReadingMode::Paged
                                   ? static_cast<QWidget*>(d->paged)
                                   : static_cast<QWidget*>(d->scroll));
    updateModeButton();
    activeView()->goToPage(d->progress.progress.page);
    activeView()->setFocus();
    updateChrome(d->progress.progress.page);

    setWindowTitle(QStringLiteral("ur-reader — %1").arg(d->book->title()));
    resize(1000, 1200);
}

MainWindow::~MainWindow() = default;

void MainWindow::buildToolBar()
{
    d->toolbar = addToolBar(QStringLiteral("Reader"));
    d->toolbar->setMovable(false);

    d->pageLabel = new QLabel(QStringLiteral("0 / 0"));
    d->pageLabel->setContentsMargins(8, 0, 8, 0);
    d->toolbar->addWidget(d->pageLabel);

    // The scrubber. It expands to fill the bar, pushing the mode toggle to
    // the right. Inverted for RTL so dragging matches page flow.
    d->slider = new HoverScrubber;
    d->slider->setRange(0, std::max(0, d->book->pageCount() - 1));
    d->slider->setInvertedAppearance(
        d->progress.view.direction == ReadingDirection::RightToLeft);
    connect(d->slider, &QSlider::valueChanged, this, [this](int value) {
        activeView()->goToPage(value);
    });
    d->toolbar->addWidget(d->slider);

    // Thumbnail preview popup. The HoverScrubber drives show/hide; the
    // ThumbnailService feeds in late-arriving images.
    d->preview = new ScrubberPreview(this);
    connect(d->slider, &HoverScrubber::hoverPage, this,
            [this](int pageIndex, QPoint anchor) {
                if (pageIndex < 0 || pageIndex >= d->book->pageCount())
                    return;
                QImage cached;
                d->preview->showForPage(pageIndex, d->book->pageCount(),
                                        cached,
                                        d->slider->mapToGlobal(anchor));
                d->thumbnailer->request(pageIndex);
            });
    connect(d->slider, &HoverScrubber::hoverLeft,
            d->preview, &ScrubberPreview::hidePreview);
    connect(d->thumbnailer.get(), &ThumbnailService::thumbnailReady,
            d->preview, &ScrubberPreview::updateThumbnail);

    d->modeButton = new QToolButton;
    d->modeButton->setToolButtonStyle(Qt::ToolButtonTextOnly);
    connect(d->modeButton, &QToolButton::clicked, this, [this]() {
        setMode(d->mode == ReadingMode::Paged ? ReadingMode::Scroll
                                              : ReadingMode::Paged);
    });
    d->toolbar->addWidget(d->modeButton);
}

void MainWindow::updateModeButton()
{
    d->modeButton->setText(d->mode == ReadingMode::Paged
                               ? QStringLiteral("Mode: Paged")
                               : QStringLiteral("Mode: Scroll"));
}

void MainWindow::updateChrome(int pageIndex)
{
    d->pageLabel->setText(
        QStringLiteral("%1 / %2").arg(pageIndex + 1).arg(d->book->pageCount()));
    const QSignalBlocker block(d->slider);
    d->slider->setValue(pageIndex);
}

ReaderView* MainWindow::activeView() const
{
    return d->mode == ReadingMode::Paged ? static_cast<ReaderView*>(d->paged)
                                         : static_cast<ReaderView*>(d->scroll);
}

void MainWindow::setMode(ReadingMode mode)
{
    if (mode == d->mode)
        return;
    const int page = activeView()->currentPage();   // carry the position over
    d->mode = mode;
    d->progress.view.mode = mode;
    d->stack->setCurrentWidget(mode == ReadingMode::Paged
                                   ? static_cast<QWidget*>(d->paged)
                                   : static_cast<QWidget*>(d->scroll));
    activeView()->goToPage(page);
    activeView()->setFocus();
    updateModeButton();
    updateChrome(page);
    scheduleProgressSave();
}

void MainWindow::toggleFullscreen()
{
    if (isFullScreen()) {
        showNormal();
        d->chrome->setFullscreen(false);
    } else {
        showFullScreen();
        d->chrome->setFullscreen(true);
    }
}

void MainWindow::toggleDoublePage()
{
    const bool on = !d->progress.view.doublePage;
    d->progress.view.doublePage = on;
    d->paged->setDoublePage(on);
    flashMessage(on ? QStringLiteral("Double page: on")
                    : QStringLiteral("Double page: off"));
    scheduleProgressSave();
}

void MainWindow::toggleDirection()
{
    const ReadingDirection dir =
        d->progress.view.direction == ReadingDirection::RightToLeft
            ? ReadingDirection::LeftToRight
            : ReadingDirection::RightToLeft;
    d->progress.view.direction = dir;
    d->paged->setDirection(dir);
    d->scroll->setDirection(dir);
    d->slider->setInvertedAppearance(dir == ReadingDirection::RightToLeft);
    flashMessage(dir == ReadingDirection::RightToLeft
                     ? QStringLiteral("Reading direction: right-to-left")
                     : QStringLiteral("Reading direction: left-to-right"));
    scheduleProgressSave();
}

void MainWindow::cycleFitMode()
{
    FitMode next = FitMode::Smart;
    switch (d->progress.view.fit) {
    case FitMode::Smart:    next = FitMode::Whole;    break;
    case FitMode::Whole:    next = FitMode::Width;    break;
    case FitMode::Width:    next = FitMode::Height;   break;
    case FitMode::Height:   next = FitMode::Original; break;
    case FitMode::Original: next = FitMode::Smart;    break;
    }
    setFitMode(next);
}

void MainWindow::setFitMode(FitMode fit)
{
    if (d->progress.view.fit == fit)
        return;
    d->progress.view.fit = fit;
    d->paged->setFitMode(fit);
    d->scroll->setFitMode(fit);   // stored; scroll always fits width for now
    flashMessage(QStringLiteral("Fit: %1")
                     .arg(QLatin1String(fitModeName(fit))));
    scheduleProgressSave();
}

void MainWindow::cycleSpreadOverride()
{
    const int pageIndex = activeView()->currentPage();
    if (pageIndex < 0 || pageIndex >= d->book->pageCount())
        return;

    Page& page = d->book->page(pageIndex);
    SpreadOverride next = SpreadOverride::Auto;
    const char*    label = "auto";
    switch (page.override) {
    case SpreadOverride::Auto:
        next = SpreadOverride::ForcePair;
        label = "always a spread";
        break;
    case SpreadOverride::ForcePair:
        next = SpreadOverride::ForceSingle;
        label = "never a spread";
        break;
    case SpreadOverride::ForceSingle:
        next = SpreadOverride::Auto;
        label = "auto";
        break;
    }
    page.override = next;

    // Persist sparsely: Auto means "no override saved".
    if (next == SpreadOverride::Auto)
        d->progress.spreadOverrides.remove(pageIndex);
    else
        d->progress.spreadOverrides.insert(pageIndex, next);

    d->paged->refreshUnits();
    flashMessage(QStringLiteral("Page %1 spread: %2")
                     .arg(pageIndex + 1)
                     .arg(QLatin1String(label)));
    scheduleProgressSave();
}

void MainWindow::promptGoToPage()
{
    const int current = activeView()->currentPage();
    bool ok = false;
    const int page = QInputDialog::getInt(
        this, QStringLiteral("Go to page"),
        QStringLiteral("Page (1–%1):").arg(d->book->pageCount()),
        current + 1, 1, d->book->pageCount(), 1, &ok);
    if (!ok)
        return;
    activeView()->goToPage(page - 1);
    activeView()->setFocus();
}

void MainWindow::flashMessage(const QString& text)
{
    d->flash->setText(text);
    d->flash->adjustSize();
    d->flash->move((width() - d->flash->width()) / 2,
                   height() - d->flash->height() - 48);
    d->flash->raise();
    d->flash->show();
    d->flashTimer.start();
}

void MainWindow::onPageChanged(int pageIndex)
{
    if (sender() != activeView())
        return;   // ignore the inactive (stacked-but-hidden) view
    d->progress.progress.page = pageIndex;
    if (pageIndex >= d->book->pageCount() - 1)
        d->progress.progress.completed = true;
    updateChrome(pageIndex);
    scheduleProgressSave();
}

void MainWindow::scheduleProgressSave()
{
    d->saveTimer.start();   // (re)start the debounce window
}

void MainWindow::keyPressEvent(QKeyEvent* event)
{
    switch (event->key()) {
    case Qt::Key_F:
        toggleFullscreen();
        return;
    case Qt::Key_Escape:
        if (isFullScreen())
            toggleFullscreen();
        return;
    case Qt::Key_M:
        setMode(d->mode == ReadingMode::Paged ? ReadingMode::Scroll
                                              : ReadingMode::Paged);
        return;
    case Qt::Key_D:
        toggleDoublePage();
        return;
    case Qt::Key_R:
        toggleDirection();
        return;
    case Qt::Key_Z:
        cycleFitMode();
        return;
    case Qt::Key_O:
        cycleSpreadOverride();
        return;
    case Qt::Key_G:
        promptGoToPage();
        return;
    default:
        QMainWindow::keyPressEvent(event);
    }
}

void MainWindow::contextMenuEvent(QContextMenuEvent* event)
{
    QMenu menu(this);
    const bool paged = d->mode == ReadingMode::Paged;

    menu.addAction(QStringLiteral("Go to page…"),
                   this, &MainWindow::promptGoToPage);
    menu.addSeparator();

    menu.addAction(paged ? QStringLiteral("Switch to scroll mode")
                         : QStringLiteral("Switch to paged mode"),
                   this, [this, paged]() {
                       setMode(paged ? ReadingMode::Scroll : ReadingMode::Paged);
                   });

    QAction* doubleAction = menu.addAction(QStringLiteral("Double page"),
                                           this, &MainWindow::toggleDoublePage);
    doubleAction->setCheckable(true);
    doubleAction->setChecked(d->progress.view.doublePage);

    QAction* rtlAction =
        menu.addAction(QStringLiteral("Right-to-left reading"),
                       this, &MainWindow::toggleDirection);
    rtlAction->setCheckable(true);
    rtlAction->setChecked(d->progress.view.direction
                          == ReadingDirection::RightToLeft);

    QMenu* fitMenu = menu.addMenu(QStringLiteral("Fit"));
    for (FitMode fit : {FitMode::Smart, FitMode::Whole, FitMode::Width,
                        FitMode::Height, FitMode::Original}) {
        QAction* a = fitMenu->addAction(
            QString::fromLatin1(fitModeName(fit)),
            this, [this, fit]() { setFitMode(fit); });
        a->setCheckable(true);
        a->setChecked(d->progress.view.fit == fit);
    }

    menu.addAction(QStringLiteral("Cycle spread override (page %1)")
                       .arg(activeView()->currentPage() + 1),
                   this, &MainWindow::cycleSpreadOverride);
    menu.addSeparator();

    menu.addAction(isFullScreen() ? QStringLiteral("Exit fullscreen")
                                  : QStringLiteral("Enter fullscreen"),
                   this, &MainWindow::toggleFullscreen);
    menu.addSeparator();
    menu.addAction(QStringLiteral("Quit"), this, &QWidget::close);
    menu.exec(event->globalPos());
}

void MainWindow::closeEvent(QCloseEvent* event)
{
    // Final flush — the debounce timer may not have fired yet.
    d->progress.progress.lastRead = QDateTime::currentDateTimeUtc();
    ProgressFile::save(d->progress);
    QMainWindow::closeEvent(event);
}

void MainWindow::resizeEvent(QResizeEvent* event)
{
    QMainWindow::resizeEvent(event);
    if (d->flash && d->flash->isVisible())
        d->flash->move((width() - d->flash->width()) / 2,
                       height() - d->flash->height() - 48);
}

bool MainWindow::eventFilter(QObject* watched, QEvent* event)
{
    if (event->type() == QEvent::MouseMove)
        d->chrome->notifyMouseActivity();
    return QMainWindow::eventFilter(watched, event);
}

} // namespace ur
