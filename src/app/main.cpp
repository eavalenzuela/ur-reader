// ur-reader — entry point.
//
// Startup wiring:
//   1. Parse the command line          -> CliOptions::parse
//   2. Load global settings            -> AppConfig::load
//   3. Open the archive, build Book    -> ComicArchive::open, Book
//   4. Compute the book id             -> computeBookId
//   5. Load saved progress (if any)    -> ProgressFile::load
//   6. Resolve reading mode + page     -> ModeResolver::resolve
//   7. Refresh book metadata, bump openCount
//   8. Construct and show MainWindow
//
// On a fatal startup error (bad args, unreadable archive) print to stderr and
// exit non-zero so a launching library app can react.

#include <QApplication>
#include <QBuffer>
#include <QDateTime>
#include <QDebug>
#include <QGuiApplication>
#include <QImageReader>
#include <QTextStream>
#include <algorithm>
#include <optional>

#include "app/cli_options.h"
#include "app/main_window.h"
#include "app/mode_resolver.h"
#include "app/probe.h"
#include "archive/comic_archive.h"
#include "core/stratified_sample.h"
#include "decode/decode_limits.h"
#include "model/book.h"
#include "model/comic_info.h"
#include "session/app_config.h"
#include "session/book_identity.h"
#include "session/progress_file.h"

namespace {

// Enough of an entry for QImageReader to report its dimensions. Every format
// we accept puts them in the first few bytes; 64 KB is generous.
constexpr qint64 kHeaderPrefixBytes = 64 * 1024;

// Probes image headers (cheap — no full decode) so reading-mode
// auto-detection has page sizes to work with at startup. We stratify the
// sample across the whole book so a book that opens on a wide cover or a
// run of front-matter spreads isn't mistaken for a webtoon based on its
// first few pages alone.
void probePageSizes(ur::ComicArchive* archive, ur::Book* book, int sampleCount)
{
    // Stratified across the whole book and read in ascending order — that
    // keeps the archive cursor on its fast path and avoids being fooled by
    // a wide cover or a run of front-matter spreads.
    //
    // Prefix reads, not whole entries: this runs on the GUI thread *before
    // the window exists*, so decompressing 20 full pages here is time the
    // user spends looking at a launcher that appears to have hung.
    for (int idx : ur::stratifiedSample(book->pageCount(), sampleCount)) {
        QByteArray bytes = archive->readEntryPrefix(idx, kHeaderPrefixBytes, nullptr);
        if (bytes.isEmpty())
            continue;
        QBuffer buffer(&bytes);
        buffer.open(QIODevice::ReadOnly);
        QImageReader reader(&buffer);
        const QSize size = reader.size();
        if (size.isValid())
            book->setPageSize(idx, size);
    }
}

} // namespace

int main(int argc, char** argv)
{
    // Stated before anything can decode: what a page image is allowed to cost
    // is our decision, not the archive's and not an inherited Qt default that
    // the environment can raise (see decode_limits.h).
    ur::applyImageDecodeLimits();

    // Non-interactive subcommands for a launching library. Detected from raw
    // argv before any application object exists, so each gets the lightest one:
    // --probe needs no GUI; --cover needs Qt's image plugins (QGuiApplication);
    // the normal launch below needs Widgets (QApplication).
    switch (ur::detectSubCommand(argc, argv)) {
    case ur::SubCommand::Probe: {
        QCoreApplication app(argc, argv);
        return ur::runProbe(app.arguments());
    }
    case ur::SubCommand::Cover: {
        QGuiApplication app(argc, argv);
        return ur::runCover(app.arguments());
    }
    case ur::SubCommand::None:
        break;
    }

    QApplication app(argc, argv);
    // App name only (no organization): keeps data paths flat —
    // ~/.local/share/ur-reader/progress — matching DESIGN.md and the dir the
    // library's handler registry reads. Setting an org would nest it under
    // <org>/<app> and the library would miss the progress files.
    app.setApplicationName(QStringLiteral("ur-reader"));

    QString error;
    const auto cli = ur::CliOptions::parse(app.arguments(), &error);
    if (!cli) {
        qCritical().noquote() << error;
        return 2;
    }
    if (cli->showHelp) {
        QTextStream(stdout) << ur::CliOptions::usage() << "\n";
        return 0;
    }
    if (cli->showVersion) {
        QTextStream(stdout) << "ur-reader " << ur::kVersion << "\n";
        return 0;
    }

    const ur::AppConfig config = ur::AppConfig::load();
    // Write the defaults out on first run. The file is the only way to reach
    // the global settings that have no in-app control (cache budget, prefetch
    // window); leaving it absent meant discovering the key names by reading
    // app_config.cpp.
    if (!ur::AppConfig::fileExists())
        config.save();

    auto archive = ur::ComicArchive::open(cli->archivePath, &error);
    if (!archive) {
        qCritical().noquote() << error;
        return 1;
    }
    auto book = std::make_unique<ur::Book>(archive.get());
    if (book->pageCount() == 0) {
        qCritical().noquote() << "archive contains no pages";
        return 1;
    }

    ur::ComicInfoHints comicInfo;
    if (archive->hasComicInfo())
        comicInfo = ur::ComicInfoHints::parse(archive->comicInfoXml());

    const QString bookId = ur::computeBookId(cli->archivePath);
    const auto saved = ur::ProgressFile::load(bookId);

    // Always sample: mode auto-detection only needs this when neither the CLI
    // nor saved state decides the mode, but the decode service also uses the
    // sampled sizes to know what a page of this book costs before it has
    // decoded one. Reading 20 image headers is a handful of 64 KB reads.
    probePageSizes(archive.get(), book.get(), 20);

    // ComicInfo per-page DoublePage hints become ForcePair overrides. Saved
    // user overrides take precedence — MainWindow re-applies them on top of
    // whatever we set here.
    for (auto it = comicInfo.pages.constBegin();
         it != comicInfo.pages.constEnd(); ++it) {
        const int idx = it.key();
        if (idx < 0 || idx >= book->pageCount())
            continue;
        if (saved && saved->spreadOverrides.contains(idx))
            continue;
        if (it.value().doublePage)
            book->page(idx).override = ur::SpreadOverride::ForcePair;
    }

    // The schema's rules for first_opened / open_count / last_read live in
    // ur-core, so every reader stamps them identically (and identically
    // safely — a hand-edited open_count no longer overflows on the way in).
    ur::ProgressData progress = ur::ProgressFile::beginSession(
        saved, bookId, cli->archivePath, book->title(), book->pageCount());

    progress.view.mode = ur::ModeResolver::resolve(
        cli->mode,
        saved ? std::optional<ur::ReadingMode>(saved->view.mode) : std::nullopt,
        *book, config.defaultMode);

    // Direction precedence: CLI > saved progress > ComicInfo Manga hint >
    // built-in default (RTL). saved overrides the struct default by virtue
    // of being applied above via value_or(saved->...), so we only consult
    // ComicInfo when no saved progress exists.
    if (cli->direction) {
        progress.view.direction = *cli->direction;
    } else if (!saved) {
        if (const auto dir = comicInfo.readingDirection())
            progress.view.direction = *dir;
    }

    int startPage = cli->page.value_or(saved ? saved->progress.page : 0);
    startPage = std::clamp(startPage, 0, book->pageCount() - 1);
    progress.progress.page = startPage;

    // Ownership of the Book passes to MainWindow.
    ur::Book* bookPtr = book.release();
    ur::MainWindow window(std::move(archive), bookPtr, progress, config);
    window.show();
    return app.exec();
}
