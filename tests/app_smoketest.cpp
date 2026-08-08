// Smoke test for the app module. Runs headless via Qt's offscreen platform:
// constructs the MainWindow, grabs its framebuffer, and checks the page
// renders and that the mode toggle works. Grabs are saved to a temp dir
// (never into the source tree).
//
//   app_smoketest <archive-path>

#include <QApplication>
#include <QEventLoop>
#include <QImage>
#include <QTemporaryDir>
#include <QTextStream>
#include <QToolBar>
#include <QTimer>
#include <cstdlib>

#include "app/hover_scrubber.h"
#include "app/main_window.h"
#include "archive/comic_archive.h"
#include "model/book.h"
#include "session/app_config.h"
#include "session/progress_file.h"
#include "view/paged_view.h"
#include "view/scroll_view.h"

namespace {

void pump(int ms)
{
    QEventLoop loop;
    QTimer::singleShot(ms, &loop, &QEventLoop::quit);
    loop.exec();
}

bool nearColour(QRgb c, int r, int g, int b, int tol = 40)
{
    return std::abs(qRed(c) - r) < tol
        && std::abs(qGreen(c) - g) < tol
        && std::abs(qBlue(c) - b) < tol;
}

} // namespace

int main(int argc, char** argv)
{
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QApplication app(argc, argv);

    QTextStream out(stdout);
    QTextStream err(stderr);

    const QStringList args = app.arguments();
    if (args.size() < 2) {
        err << "usage: app_smoketest <archive-path>\n";
        return 2;
    }

    QString error;
    auto archive = ur::ComicArchive::open(args.at(1), &error);
    if (!archive) {
        err << "open failed: " << error << "\n";
        return 1;
    }
    ur::Book* book = new ur::Book(archive.get());

    ur::ProgressData progress;
    // A real-shaped id: ProgressFile::save() rejects anything that would not
    // map back to a file name a consumer could validate.
    progress.book.id = QStringLiteral(
        "p1:1111111111111111111111111111111111111111111111111111111111111111");
    progress.book.path = args.at(1);
    progress.book.pageCount = book->pageCount();
    progress.view.mode = ur::ReadingMode::Paged;
    progress.view.direction = ur::ReadingDirection::RightToLeft;
    progress.view.fit = ur::FitMode::Whole;
    progress.progress.page = 0;

    int passed = 0;
    int failed = 0;
    const auto check = [&](const char* what, bool ok) {
        out << (ok ? "  PASS  " : "  FAIL  ") << what << "\n";
        ok ? ++passed : ++failed;
    };

    QTemporaryDir grabs;
    const auto grabPath = [&](const char* name) {
        return grabs.filePath(QLatin1String(name));
    };

    // Scoped so the window is destroyed while we can still report on it.
    {
    ur::MainWindow window(std::move(archive), book, progress, ur::AppConfig{});
    window.resize(900, 1100);
    window.show();
    pump(1000);

    {
        const QImage img = window.grab().toImage();
        img.save(grabPath("_app_paged.png"));
        check("window grab is non-null", !img.isNull());
        const QRgb c = img.pixel(img.width() / 2, img.height() * 2 / 3);
        check("paged view shows page 0 cover (blue)", nearColour(c, 40, 60, 120));
    }

    window.setMode(ur::ReadingMode::Scroll);
    pump(600);
    {
        const QImage img = window.grab().toImage();
        img.save(grabPath("_app_scroll.png"));
        const QRgb c = img.pixel(img.width() / 2, img.height() * 2 / 3);
        check("setMode(Scroll) keeps page 0 cover (blue)",
              nearColour(c, 40, 60, 120));
    }

    // --- view-option toggles ------------------------------------------------
    // Exercise the toggles end-to-end (paged mode) and confirm the window
    // still renders the cover afterwards — regressions here usually crash or
    // blank the view rather than subtly recolour it.
    window.setMode(ur::ReadingMode::Paged);
    pump(300);
    window.toggleDoublePage();      // on
    pump(300);
    window.toggleDoublePage();      // back off
    window.toggleDirection();       // LTR
    window.toggleDirection();       // back to RTL
    window.cycleFitMode();          // smart -> whole
    window.setFitMode(ur::FitMode::Smart);
    window.cycleSpreadOverride();   // page 0: auto -> pair
    window.cycleSpreadOverride();   //         pair -> single
    window.cycleSpreadOverride();   //         single -> auto
    pump(600);
    {
        const QImage img = window.grab().toImage();
        const QRgb c = img.pixel(img.width() / 2, img.height() * 2 / 3);
        check("view toggles round-trip keeps page 0 cover (blue)",
              nearColour(c, 40, 60, 120));
    }

    // --- "completed" must latch on the final spread -------------------------
    // pageChanged carries the *first* page of a unit, so with double-page on
    // a book whose last unit is a pair could never satisfy "reached the last
    // page": the volume stayed unfinished forever, and the library that
    // mirrors the flag kept it on the Reading shelf.
    {
        window.setMode(ur::ReadingMode::Paged);
        window.toggleDoublePage();                       // pairs: [0] [1,2] [3,4]
        pump(200);
        window.findChild<ur::PagedView*>()->goToPage(book->pageCount() - 1);
        pump(1200);                                      // let the save debounce fire
        const auto saved = ur::ProgressFile::load(progress.book.id);
        check("progress: saved at all", saved.has_value());
        check("progress: completed latches on a final double-page spread",
              saved && saved->progress.completed);
        window.toggleDoublePage();                       // back off
        pump(200);
    }

    // --- chrome must not hide out from under a scrubber drag ----------------
    // The mouse-activity filter used to be installed on the page viewports
    // only, so in fullscreen the toolbar hid itself two seconds into a drag —
    // while the button was still held and the cursor was on the slider.
    {
        window.setMode(ur::ReadingMode::Paged);
        window.toggleFullscreen();
        pump(200);
        auto* slider = window.findChild<ur::HoverScrubber*>();
        check("fullscreen: the scrubber exists", slider != nullptr);
        if (slider) {
            emit slider->sliderPressed();
            pump(2400);              // past the 2s idle timeout
            check("fullscreen: chrome stays up while the scrubber is held",
                  window.findChild<QToolBar*>()->isVisible());
            emit slider->sliderReleased();
        }
        window.toggleFullscreen();
        pump(200);
    }

    // --- teardown after reading in scroll mode ------------------------------
    // Leaving the window in scroll mode, scrolled off the top, is the exact
    // state that used to SIGSEGV on quit: tearing down the scene resets the
    // scrollbar, which emitted pageChanged into an already-freed Impl. The
    // state was persisted, so every later launch of that book crashed too.
    // Reaching the end of this scope without crashing IS the check.
    window.setMode(ur::ReadingMode::Scroll);
    pump(300);
    window.findChild<ur::ScrollView*>()->goToPage(3);
    pump(400);
    }
    check("teardown after scroll-mode reading does not crash", true);

    // --- HoverScrubber pageAtX ----------------------------------------------
    // Set up a 5-page slider 400 px wide; verify the endpoints and a couple
    // of midpoints, and confirm RTL inversion flips the mapping.
    {
        ur::HoverScrubber s;
        s.resize(400, 24);
        s.setRange(0, 4);

        s.setInvertedAppearance(false);
        check("scrubber: LTR x=0 -> page 0", s.pageAtX(0) == 0);
        check("scrubber: LTR x=400 -> page 4", s.pageAtX(400) == 4);
        const int midLtr = s.pageAtX(200);
        check("scrubber: LTR mid is page 2", midLtr == 2);

        s.setInvertedAppearance(true);
        check("scrubber: RTL x=0 -> page 4", s.pageAtX(0) == 4);
        check("scrubber: RTL x=400 -> page 0", s.pageAtX(400) == 0);
    }

    out << "app smoke test: " << passed << " passed, " << failed << " failed\n";
    return failed == 0 ? 0 : 1;
}
