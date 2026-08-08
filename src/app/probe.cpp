#include "app/probe.h"

#include <QBuffer>
#include <QDir>
#include <QFileInfo>
#include <QImage>
#include <QImageReader>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QRegularExpression>
#include <QTextStream>
#include <cstring>
#include <optional>

#include "archive/comic_archive.h"
#include "decode/decode_limits.h"
#include "model/book.h"
#include "model/comic_info.h"
#include "session/book_identity.h"

namespace ur {

namespace {

// Parsed arguments shared by both subcommands.
struct SubArgs {
    QString path;          // required positional archive path
    QString out;           // --out (cover only)
    int     max = 512;     // --max longest edge in px (cover only)
    QString error;         // non-empty => bad arguments
};

// Walks arguments() (args[0] is the program), skipping the subcommand token.
SubArgs parseSubArgs(const QStringList& args)
{
    SubArgs r;
    for (int i = 1; i < args.size(); ++i) {
        const QString arg = args.at(i);
        const QString key = arg.section(QLatin1Char('='), 0, 0);
        const auto valueFor = [&]() -> QString {
            if (arg.contains(QLatin1Char('=')))
                return arg.section(QLatin1Char('='), 1);
            if (i + 1 < args.size())
                return args.at(++i);
            return QString();
        };

        if (key == QLatin1String("--probe") || key == QLatin1String("--cover")) {
            // The subcommand token. detectSubCommand() deliberately accepts
            // "--probe=<path>", so the value has to land somewhere: dropping
            // it here made that documented form always fail with "missing
            // <path>".
            if (arg.contains(QLatin1Char('=')) && r.path.isEmpty())
                r.path = arg.section(QLatin1Char('='), 1);
            continue;
        } else if (key == QLatin1String("--out")) {
            r.out = valueFor();
        } else if (key == QLatin1String("--max")) {
            bool ok = false;
            r.max = valueFor().toInt(&ok);
            if (!ok || r.max <= 0) {
                r.error = QStringLiteral("--max requires a positive integer");
                return r;
            }
        } else if (arg.startsWith(QLatin1String("--"))) {
            r.error = QStringLiteral("unknown option: %1").arg(arg);
            return r;
        } else if (r.path.isEmpty()) {
            r.path = arg;
        } else {
            r.error = QStringLiteral("unexpected extra argument: %1").arg(arg);
            return r;
        }
    }
    if (r.path.isEmpty())
        r.error = QStringLiteral("missing <path>");
    return r;
}

// Best-effort series / volume from a (filename-derived) title. Conservative:
// only explicit volume markers (v01, vol 3, volume 2, #4, or a trailing bare
// number) count; anything ambiguous yields no series and no volume, so the
// library shows the title untouched and the user can group manually.
struct SeriesVolume {
    QString             series;   // empty => unknown
    std::optional<int>  volume;
};

SeriesVolume parseSeriesVolume(const QString& title)
{
    SeriesVolume sv;

    static const QRegularExpression reMarked(
        QStringLiteral("(?:\\b(?:v|vol|volume|book)\\.?\\s*|#)0*(\\d{1,4})\\b"),
        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression reTrailing(
        QStringLiteral("^(.*\\S)\\s+0*(\\d{1,4})\\s*$"));
    // Trailing separators to peel off the series tail (" - ", "_", spaces).
    static const QRegularExpression reTail(
        QStringLiteral("[\\s_\\-.]+$"));

    auto trimSeries = [&](QString s) {
        return s.remove(reTail).trimmed();
    };

    // Prefer the last explicit marker (volume tokens sit near the end).
    QRegularExpressionMatch last;
    auto it = reMarked.globalMatch(title);
    while (it.hasNext())
        last = it.next();
    if (last.hasMatch()) {
        sv.volume = last.captured(1).toInt();
        sv.series = trimSeries(title.left(last.capturedStart()));
        return sv;
    }

    const QRegularExpressionMatch tail = reTrailing.match(title);
    if (tail.hasMatch()) {
        sv.volume = tail.captured(2).toInt();
        sv.series = trimSeries(tail.captured(1));
    }
    return sv;
}

// Opens the archive and builds a Book, reporting errors to stderr with the
// shared exit-code convention. Returns nullptrs (and sets *rc) on failure.
std::unique_ptr<ComicArchive> openOrReport(const QString& path,
                                           std::unique_ptr<Book>* book,
                                           int* rc)
{
    QTextStream err(stderr);
    QString error;
    auto archive = ComicArchive::open(path, &error);
    if (!archive) {
        err << error << "\n";
        *rc = 1;
        return nullptr;
    }
    auto b = std::make_unique<Book>(archive.get());
    if (b->pageCount() == 0) {
        err << "archive contains no pages\n";
        *rc = 1;
        return nullptr;
    }
    *book = std::move(b);
    return archive;
}

} // namespace

SubCommand detectSubCommand(int argc, char** argv)
{
    // Exact matches only ("--probe" or "--probe="), so an unknown option like
    // "--probex" falls through to the normal launch path's error reporting.
    const auto matches = [](const char* arg, const char* name, size_t len) {
        return std::strncmp(arg, name, len) == 0
            && (arg[len] == '\0' || arg[len] == '=');
    };
    for (int i = 1; i < argc; ++i) {
        if (matches(argv[i], "--probe", 7))
            return SubCommand::Probe;
        if (matches(argv[i], "--cover", 7))
            return SubCommand::Cover;
    }
    return SubCommand::None;
}

int runProbe(const QStringList& args)
{
    QTextStream err(stderr);
    const SubArgs a = parseSubArgs(args);
    if (!a.error.isEmpty()) {
        err << "ur-reader --probe: " << a.error << "\n";
        return 2;
    }

    int rc = 0;
    std::unique_ptr<Book> book;
    auto archive = openOrReport(a.path, &book, &rc);
    if (!archive)
        return rc;

    // Filename heuristics first, then real ComicInfo.xml metadata on top —
    // explicit metadata beats guessing, but both stay best-effort hints.
    SeriesVolume sv = parseSeriesVolume(book->title());
    QString title = book->title();
    if (archive->hasComicInfo()) {
        const ComicInfoHints info = ComicInfoHints::parse(archive->comicInfoXml());
        if (!info.title.isEmpty())
            title = info.title;
        if (!info.series.isEmpty())
            sv.series = info.series;
        if (info.volume)
            sv.volume = info.volume;
        else if (info.number)
            sv.volume = info.number;   // issue number: the closest analogue
    }

    QJsonObject obj;
    obj["id"] = computeBookId(a.path);
    obj["title"] = title;
    obj["page_count"] = book->pageCount();
    obj["kind"] = QStringLiteral("comic");
    obj["series"] = sv.series.isEmpty() ? QJsonValue(QJsonValue::Null)
                                        : QJsonValue(sv.series);
    obj["volume"] = sv.volume ? QJsonValue(*sv.volume)
                              : QJsonValue(QJsonValue::Null);

    QTextStream out(stdout);
    out << QString::fromUtf8(
               QJsonDocument(obj).toJson(QJsonDocument::Compact))
        << "\n";
    return 0;
}

int runCover(const QStringList& args)
{
    applyImageDecodeLimits();
    QTextStream err(stderr);
    const SubArgs a = parseSubArgs(args);
    if (!a.error.isEmpty()) {
        err << "ur-reader --cover: " << a.error << "\n";
        return 2;
    }
    if (a.out.isEmpty()) {
        err << "ur-reader --cover: --out <png> is required\n";
        return 2;
    }

    int rc = 0;
    std::unique_ptr<Book> book;
    auto archive = openOrReport(a.path, &book, &rc);
    if (!archive)
        return rc;

    // The cover is the first natural-sorted image (page index 0).
    QString error;
    QByteArray bytes = archive->readEntry(0, &error);
    if (bytes.isEmpty()) {
        err << "could not read cover page: " << error << "\n";
        return 1;
    }

    QBuffer buffer(&bytes);
    buffer.open(QIODevice::ReadOnly);
    QImageReader reader(&buffer);

    // Downscale to the longest-edge target with setScaledSize so we never
    // decode pixels we'll throw away; never upscale a small cover.
    const QSize full = reader.size();
    QString sizeError;
    if (!decodableSize(full, &sizeError)) {
        // setScaledSize is a request, not a guarantee — codecs that cannot
        // scale during decode still allocate the full image first.
        err << "could not decode cover page: " << sizeError << "\n";
        return 1;
    }
    if (full.isValid() && (full.width() > a.max || full.height() > a.max)) {
        QSize scaled = full;
        scaled.scale(a.max, a.max, Qt::KeepAspectRatio);
        reader.setScaledSize(scaled);
    }

    const QImage image = reader.read();
    if (image.isNull()) {
        err << "could not decode cover page: " << reader.errorString() << "\n";
        return 1;
    }

    QDir().mkpath(QFileInfo(a.out).absolutePath());
    if (!image.save(a.out, "PNG")) {
        err << "could not write cover to " << a.out << "\n";
        return 1;
    }
    return 0;
}

} // namespace ur
