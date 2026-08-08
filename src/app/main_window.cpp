#include "app/main_window.h"

#include <QAction>
#include <QActionGroup>
#include <QBrush>
#include <QCloseEvent>
#include <QContextMenuEvent>
#include <QDateTime>
#include <QDebug>
#include <QEvent>
#include <QInputDialog>
#include <QKeyEvent>
#include <QLabel>
#include <QMenu>
#include <QMessageBox>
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
    ProgressData lastSaved;   // debounce baseline; see scheduleProgressSave
    AppConfig    config;
    ReadingMode  mode = ReadingMode::Paged;

    // A ReaderView only gets the Book once its mode is actually shown.
    // ScrollView builds one scene item per page and subscribes to every
    // decoded page, so priming the hidden view doubled the memory cost of
    // reading in the *other* mode.
    bool pagedReady = false;
    bool scrollReady = false;

    QAction* fitMenuAction = nullptr;   // disabled outside paged mode

    // The keybindings, as real QActions. A QAction carries its shortcut into
    // any menu that shows it, which is the only way a reader ever discovers
    // that the keys exist.
    QAction* actGoTo = nullptr;
    QAction* actMode = nullptr;
    QAction* actDouble = nullptr;
    QAction* actRtl = nullptr;
    QAction* actSpread = nullptr;
    QAction* actAutoTrim = nullptr;
    QAction* actSnap = nullptr;
    QAction* actCoverAlone = nullptr;
    QAction* actFullscreen = nullptr;
    QAction* actShortcuts = nullptr;
    QAction* actNext = nullptr;
    QAction* actPrev = nullptr;
    QAction* actFirst = nullptr;
    QAction* actLast = nullptr;
    QAction* actQuit = nullptr;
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

    ensureViewReady(d->mode);   // the other view is primed when it is shown

    d->stack = new QStackedWidget;
    d->stack->addWidget(d->paged);
    d->stack->addWidget(d->scroll);
    setCentralWidget(d->stack);

    // --- chrome ---
    d->chrome = new ChromeController(this);
    buildActions();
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
    connect(&d->saveTimer, &QTimer::timeout, this, [this]() { flushProgress(); });
    // The baseline stays empty on purpose: beginSession() has already bumped
    // open_count and stamped last_read, and those are changes that must reach
    // the file. Everything after the first write is compared against what we
    // actually wrote.

    // --- initial mode + page ---
    d->stack->setCurrentWidget(d->mode == ReadingMode::Paged
                                   ? static_cast<QWidget*>(d->paged)
                                   : static_cast<QWidget*>(d->scroll));
    updateModeButton();
    d->actDouble->setChecked(d->progress.view.doublePage);
    d->actRtl->setChecked(d->progress.view.direction == ReadingDirection::RightToLeft);
    d->actAutoTrim->setChecked(d->progress.view.autoTrim);
    d->actSnap->setChecked(d->progress.view.snap);
    d->actCoverAlone->setChecked(d->progress.view.coverAlone);
    activeView()->goToPage(d->progress.progress.page);
    activeView()->setFocus();
    updateChrome(d->progress.progress.page);

    setWindowTitle(QStringLiteral("ur-reader — %1").arg(d->book->title()));
    resize(1000, 1200);

    if (d->archive && d->archive->truncated()) {
        // The archive layer salvaged what it could; say so once rather than
        // letting the reader wonder where the rest of the chapter went.
        QTimer::singleShot(0, this, [this]() {
            flashMessage(QStringLiteral(
                "Archive is damaged — showing the %1 readable pages")
                             .arg(d->book->pageCount()));
        });
    }
}

void MainWindow::ensureViewReady(ReadingMode mode)
{
    if (mode == ReadingMode::Paged) {
        if (d->pagedReady)
            return;
        d->pagedReady = true;
        d->paged->setBook(d->book.get(), d->decoder.get());
    } else {
        if (d->scrollReady)
            return;
        d->scrollReady = true;
        d->scroll->setBook(d->book.get(), d->decoder.get());
    }
}

MainWindow::~MainWindow()
{
    // Destruction order is the whole of this function.
    //
    // Left alone, ~QWidget deletes the child views *after* this body has run
    // and after `d` is gone — so a view tearing down its scene (which resets
    // a scrollbar, which emits pageChanged) reached a freed Impl, and the
    // views' own Book*/DecodeService* pointers were already dangling. Any
    // webtoon read past the top crashed on quit, and since that state is what
    // gets persisted, so did every later launch of the same book.
    //
    // So: cut the signals back to this window, then delete the views here,
    // while everything they refer to is still alive.
    disconnect(d->paged, nullptr, this, nullptr);
    disconnect(d->scroll, nullptr, this, nullptr);
    delete d->stack;
    d->stack = nullptr;
    d->paged = nullptr;
    d->scroll = nullptr;
}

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
        // Hand the keyboard back. Without this a single click on the scrubber
        // leaves focus on the slider, where Space does nothing and the arrow
        // keys move the *slider* — in RTL, in the wrong direction.
        activeView()->setFocus();
    });
    // Dragging the scrubber is mouse activity even though the pointer never
    // crosses the page, and it must not be interrupted by the chrome hiding.
    connect(d->slider, &QSlider::sliderPressed, this,
            [this]() { d->chrome->setHideInhibited(true); });
    connect(d->slider, &QSlider::sliderReleased, this,
            [this]() { d->chrome->setHideInhibited(false); });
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

    // Hovering the chrome counts as activity too; the filter used to be on
    // the page viewports only, so in fullscreen the toolbar hid itself while
    // the cursor was sitting on it.
    d->toolbar->setMouseTracking(true);
    d->toolbar->installEventFilter(this);
    d->slider->installEventFilter(this);
    d->modeButton->installEventFilter(this);
}

void MainWindow::buildActions()
{
    const auto add = [this](const QString& text, const QKeySequence& key,
                            auto&& slot) {
        auto* a = new QAction(text, this);
        if (!key.isEmpty())
            a->setShortcut(key);
        connect(a, &QAction::triggered, this, slot);
        addAction(a);   // window-scoped: works wherever focus is
        return a;
    };

    d->actGoTo = add(QStringLiteral("Go to page…"), QKeySequence(Qt::Key_G),
                     [this]() { promptGoToPage(); });
    d->actMode = add(QStringLiteral("Switch reading mode"), QKeySequence(Qt::Key_M),
                     [this]() {
                         setMode(d->mode == ReadingMode::Paged ? ReadingMode::Scroll
                                                               : ReadingMode::Paged);
                     });
    d->actDouble = add(QStringLiteral("Double page"), QKeySequence(Qt::Key_D),
                       [this]() { toggleDoublePage(); });
    d->actDouble->setCheckable(true);
    d->actRtl = add(QStringLiteral("Right-to-left reading"), QKeySequence(Qt::Key_R),
                    [this]() { toggleDirection(); });
    d->actRtl->setCheckable(true);
    d->actSpread = add(QStringLiteral("Cycle spread override"),
                       QKeySequence(Qt::Key_O),
                       [this]() { cycleSpreadOverride(); });
    d->actAutoTrim = add(QStringLiteral("Auto-trim borders"), QKeySequence(Qt::Key_T),
                         [this]() { toggleAutoTrim(); });
    d->actAutoTrim->setCheckable(true);
    d->actSnap = add(QStringLiteral("Snap to page boundaries"),
                     QKeySequence(Qt::Key_S), [this]() { toggleSnap(); });
    d->actSnap->setCheckable(true);
    d->actCoverAlone = add(QStringLiteral("Cover alone"), QKeySequence(),
                           [this]() { toggleCoverAlone(); });
    d->actCoverAlone->setCheckable(true);
    d->actFullscreen = add(QStringLiteral("Fullscreen"), QKeySequence(Qt::Key_F),
                           [this]() { toggleFullscreen(); });
    d->actShortcuts = add(QStringLiteral("Keyboard shortcuts…"),
                          QKeySequence(Qt::Key_F1), [this]() { showShortcuts(); });
    // '?' is the conventional second binding for a help sheet.
    d->actShortcuts->setShortcuts({QKeySequence(Qt::Key_F1),
                                   QKeySequence(Qt::Key_Question)});

    // Navigation entries exist so the menu is an honest inventory of what the
    // reader can do; the keys themselves are handled by the focused view.
    d->actNext = add(QStringLiteral("Next page"), QKeySequence(),
                     [this]() { activeView()->advance(+1);
                                activeView()->setFocus(); });
    d->actPrev = add(QStringLiteral("Previous page"), QKeySequence(),
                     [this]() { activeView()->advance(-1);
                                activeView()->setFocus(); });
    d->actFirst = add(QStringLiteral("First page"), QKeySequence(),
                      [this]() { activeView()->goToPage(0); activeView()->setFocus(); });
    d->actLast = add(QStringLiteral("Last page"), QKeySequence(),
                     [this]() { activeView()->goToPage(d->book->pageCount() - 1);
                                activeView()->setFocus(); });
    d->actQuit = add(QStringLiteral("Quit"), QKeySequence::Quit,
                     [this]() { close(); });
}

void MainWindow::showShortcuts()
{
    // Measured on a live window before this existed: zero menu bars, zero
    // shortcuts, zero tooltips. Every key was in a raw switch statement and
    // documented only in the README.
    static const char* const kRows[][2] = {
        {"Click left / right half", "Previous / next (mapped to reading order)"},
        {"Drag (scroll mode)",      "Scroll continuously"},
        {"Space / PageDown",        "Next"},
        {"Backspace / PageUp",      "Previous"},
        {"← →",                     "Page by physical direction"},
        {"↑ ↓ / wheel",             "Pan within a page / scroll"},
        {"Home / End",              "First / last page"},
        {"G",                       "Go to page…"},
        {"M",                       "Toggle paged ↔ scroll"},
        {"D",                       "Toggle double-page spreads"},
        {"R",                       "Toggle reading direction"},
        {"Z",                       "Cycle fit mode (paged)"},
        {"O",                       "Cycle this page's spread override"},
        {"T",                       "Toggle auto-trim borders"},
        {"S",                       "Toggle snap to page (scroll)"},
        {"Ctrl+wheel, + - 0",       "Zoom in / out / reset (paged)"},
        {"F / Esc",                 "Enter / leave fullscreen"},
        {"F1 or ?",                 "This list"},
    };

    QString html = QStringLiteral("<table cellpadding='4'>");
    for (const auto& row : kRows) {
        html += QStringLiteral("<tr><td><b>%1</b></td><td>%2</td></tr>")
                    .arg(QString::fromUtf8(row[0]).toHtmlEscaped(),
                         QString::fromUtf8(row[1]).toHtmlEscaped());
    }
    html += QStringLiteral("</table>");

    QMessageBox box(this);
    box.setWindowTitle(QStringLiteral("Keyboard & mouse"));
    box.setTextFormat(Qt::RichText);
    box.setText(html);
    box.exec();
}

void MainWindow::toggleAutoTrim()
{
    const bool on = !d->progress.view.autoTrim;
    d->progress.view.autoTrim = on;
    d->decoder->setAutoTrim(on);
    if (d->actAutoTrim)
        d->actAutoTrim->setChecked(on);
    flashMessage(on ? QStringLiteral("Auto-trim borders: on")
                    : QStringLiteral("Auto-trim borders: off"));
    scheduleProgressSave();
}

void MainWindow::toggleSnap()
{
    const bool on = !d->progress.view.snap;
    d->progress.view.snap = on;
    d->scroll->setSnap(on);
    if (d->actSnap)
        d->actSnap->setChecked(on);
    flashMessage(on ? QStringLiteral("Snap to page: on")
                    : QStringLiteral("Snap to page: off"));
    scheduleProgressSave();
}

void MainWindow::toggleCoverAlone()
{
    const bool on = !d->progress.view.coverAlone;
    d->progress.view.coverAlone = on;
    d->paged->setCoverAlone(on);
    if (d->actCoverAlone)
        d->actCoverAlone->setChecked(on);
    flashMessage(on ? QStringLiteral("Cover alone: on")
                    : QStringLiteral("Cover alone: off"));
    scheduleProgressSave();
}

void MainWindow::nudgePairOffset(int delta)
{
    const int next = std::clamp(d->progress.view.pairOffset + delta, -8, 8);
    if (next == d->progress.view.pairOffset)
        return;
    d->progress.view.pairOffset = next;
    d->paged->setPairOffset(next);
    flashMessage(QStringLiteral("Pair offset: %1").arg(next));
    scheduleProgressSave();
}

void MainWindow::setBackgroundColor(const QColor& color)
{
    if (!color.isValid() || color == d->config.backgroundColor)
        return;
    d->config.backgroundColor = color;
    const QBrush brush(color);
    d->paged->setBackgroundBrush(brush);
    d->scroll->setBackgroundBrush(brush);
    // Background is a global setting, so it belongs in the config file rather
    // than in this book's progress.
    d->config.save();
    flashMessage(QStringLiteral("Background: %1").arg(color.name()));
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
    ensureViewReady(mode);
    d->mode = mode;
    d->progress.view.mode = mode;
    if (d->fitMenuAction)
        d->fitMenuAction->setEnabled(mode == ReadingMode::Paged);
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
    if (d->actDouble)
        d->actDouble->setChecked(on);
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
    if (d->actRtl)
        d->actRtl->setChecked(dir == ReadingDirection::RightToLeft);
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
    // Scroll mode always fits the viewport width — that is what continuous
    // vertical reading means. Changing the fit there used to silently re-fit
    // the *paged* view and flash a confirmation for something the reader
    // could not see happen.
    if (d->mode != ReadingMode::Scroll) {
        d->progress.view.fit = fit;
        d->paged->setFitMode(fit);
        flashMessage(QStringLiteral("Fit: %1")
                         .arg(QLatin1String(fitModeName(fit))));
        scheduleProgressSave();
    } else {
        flashMessage(QStringLiteral("Fit modes apply to paged mode"));
    }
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
    // The position is recorded from the *last* page on screen: in a spread the
    // signal carries the first of the pair, so a final unit of [n-2, n-1]
    // would otherwise never satisfy "reached the end" and the book would sit
    // in the library's "Reading" shelf forever. markPosition() owns the rest
    // of that rule (it is sticky by contract).
    d->progress.markPosition(activeView()->currentPageEnd(),
                             d->book->pageCount());
    updateChrome(pageIndex);
    scheduleProgressSave();
}

void MainWindow::scheduleProgressSave()
{
    d->saveTimer.start();   // (re)start the debounce window
}

void MainWindow::flushProgress()
{
    // Debounce on content, not just on time. Every write is seen by whatever
    // is watching the progress directory — a library's file watcher answers a
    // rewrite with a rescan — so a timer firing on state nothing changed is a
    // cost paid in another process.
    if (d->progress.sameStateAs(d->lastSaved))
        return;
    d->progress.progress.lastRead = QDateTime::currentDateTimeUtc();
    if (!ProgressFile::save(d->progress)) {
        // Losing the reader's place is worth a word; it is not worth a modal
        // dialog in the middle of reading.
        qWarning("ur-reader: could not save progress for %s",
                 qUtf8Printable(d->progress.book.id));
        return;
    }
    d->lastSaved = d->progress;
}

void MainWindow::keyPressEvent(QKeyEvent* event)
{
    // Everything else is a QAction with a shortcut (see buildActions), which
    // also makes it visible in the context menu. Esc stays here because it
    // only means anything in fullscreen.
    if (event->key() == Qt::Key_Escape && isFullScreen()) {
        toggleFullscreen();
        return;
    }
    QMainWindow::keyPressEvent(event);
}

void MainWindow::contextMenuEvent(QContextMenuEvent* event)
{
    QMenu menu(this);
    const bool paged = d->mode == ReadingMode::Paged;

    // Built from the same QActions as the keybindings, so every entry shows
    // the key it is bound to and the menu cannot drift out of date.
    menu.addAction(d->actGoTo);
    QMenu* navMenu = menu.addMenu(QStringLiteral("Navigate"));
    navMenu->addAction(d->actNext);
    navMenu->addAction(d->actPrev);
    navMenu->addSeparator();
    navMenu->addAction(d->actFirst);
    navMenu->addAction(d->actLast);
    menu.addSeparator();

    d->actMode->setText(paged ? QStringLiteral("Switch to scroll mode")
                              : QStringLiteral("Switch to paged mode"));
    menu.addAction(d->actMode);
    menu.addAction(d->actDouble);
    menu.addAction(d->actRtl);

    QMenu* fitMenu = menu.addMenu(QStringLiteral("Fit"));
    d->fitMenuAction = fitMenu->menuAction();
    d->fitMenuAction->setEnabled(paged);   // scroll mode always fits width
    for (FitMode fit : {FitMode::Smart, FitMode::Whole, FitMode::Width,
                        FitMode::Height, FitMode::Original}) {
        QAction* a = fitMenu->addAction(
            QString::fromLatin1(fitModeName(fit)),
            this, [this, fit]() { setFitMode(fit); });
        a->setCheckable(true);
        a->setChecked(d->progress.view.fit == fit);
    }

    // The options DESIGN.md lists as in-scope but that had no control at all:
    // reachable only by hand-authoring the config file before this.
    QMenu* viewMenu = menu.addMenu(QStringLiteral("View options"));
    viewMenu->addAction(d->actAutoTrim);
    viewMenu->addAction(d->actSnap);
    viewMenu->addAction(d->actCoverAlone);
    viewMenu->addAction(QStringLiteral("Pair offset −1"), this,
                        [this]() { nudgePairOffset(-1); });
    viewMenu->addAction(QStringLiteral("Pair offset +1 (now %1)")
                            .arg(d->progress.view.pairOffset),
                        this, [this]() { nudgePairOffset(+1); });
    QMenu* bgMenu = viewMenu->addMenu(QStringLiteral("Background"));
    for (const auto& [name, color] :
         {std::pair{QStringLiteral("Black"), QColor(0, 0, 0)},
          std::pair{QStringLiteral("Dark gray"), QColor(40, 40, 40)},
          std::pair{QStringLiteral("White"), QColor(255, 255, 255)}}) {
        QAction* a = bgMenu->addAction(
            name, this, [this, c = color]() { setBackgroundColor(c); });
        a->setCheckable(true);
        a->setChecked(d->config.backgroundColor == color);
    }

    menu.addAction(d->actSpread);
    d->actSpread->setText(QStringLiteral("Cycle spread override (page %1)")
                              .arg(activeView()->currentPage() + 1));
    menu.addSeparator();

    d->actFullscreen->setText(isFullScreen() ? QStringLiteral("Exit fullscreen")
                                             : QStringLiteral("Enter fullscreen"));
    menu.addAction(d->actFullscreen);
    menu.addAction(d->actShortcuts);
    menu.addSeparator();
    menu.addAction(d->actQuit);
    menu.exec(event->globalPos());
}

void MainWindow::closeEvent(QCloseEvent* event)
{
    d->saveTimer.stop();
    flushProgress();   // the debounce timer may not have fired yet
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
    if (event->type() == QEvent::MouseMove
        || event->type() == QEvent::Enter
        || event->type() == QEvent::HoverMove) {
        d->chrome->notifyMouseActivity();
    }
    return QMainWindow::eventFilter(watched, event);
}

} // namespace ur
