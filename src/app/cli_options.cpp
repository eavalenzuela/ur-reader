#include "app/cli_options.h"


namespace ur {

QString CliOptions::usage()
{
    return QStringLiteral(
        "usage: ur-reader <archive> [--page N] [--mode paged|scroll]\n"
        "                 [--direction rtl|ltr] [--session-id ID]\n"
        "       (--session-id is accepted and ignored: the reader records no\n"
        "        per-launch identity — see DESIGN.md)\n"
        "       ur-reader --probe <archive>\n"
        "       ur-reader --cover <archive> --out <png> [--max 512]\n"
        "       ur-reader --help | --version");
}

std::optional<CliOptions> CliOptions::parse(const QStringList& args, QString* error)
{
    const auto fail = [error](const QString& msg) -> std::optional<CliOptions> {
        if (error)
            *error = msg;
        return std::nullopt;
    };

    CliOptions opt;

    for (int i = 1; i < args.size(); ++i) {
        const QString arg = args.at(i);
        const QString key = arg.section(QLatin1Char('='), 0, 0);

        // Resolves the value for an option, supporting "--opt=value" and
        // "--opt value". Advances `i` when it consumes the next argument.
        const auto valueFor = [&]() -> QString {
            if (arg.contains(QLatin1Char('=')))
                return arg.section(QLatin1Char('='), 1);
            if (i + 1 < args.size())
                return args.at(++i);
            return QString();
        };

        if (key == QLatin1String("--help") || key == QLatin1String("-h")) {
            opt.showHelp = true;
            return opt;
        } else if (key == QLatin1String("--version")) {
            opt.showVersion = true;
            return opt;
        } else if (key == QLatin1String("--page")) {
            bool ok = false;
            const int page = valueFor().toInt(&ok);
            if (!ok)
                return fail(QStringLiteral("--page requires an integer"));
            opt.page = page;
        } else if (key == QLatin1String("--mode")) {
            // The spellings come from ur-core, which is also what writes them
            // into the progress file — one vocabulary, so a value the library
            // reads back is always a value the reader accepts.
            bool ok = false;
            const ReadingMode m = readingModeFromString(valueFor(), &ok);
            if (!ok)
                return fail(QStringLiteral("--mode must be 'paged' or 'scroll'"));
            opt.mode = m;
        } else if (key == QLatin1String("--direction")) {
            bool ok = false;
            const ReadingDirection dir =
                readingDirectionFromString(valueFor(), &ok);
            if (!ok)
                return fail(QStringLiteral("--direction must be 'rtl' or 'ltr'"));
            opt.direction = dir;
        } else if (key == QLatin1String("--session-id")) {
            // Accepted so a library that passes one is not rejected, then
            // deliberately dropped: nothing in the progress schema records a
            // session, so pretending otherwise would be the lie. See
            // CliOptions::sessionId.
            opt.sessionId = valueFor();
        } else if (arg.startsWith(QLatin1String("--"))) {
            return fail(QStringLiteral("unknown option: %1").arg(arg));
        } else if (opt.archivePath.isEmpty()) {
            opt.archivePath = arg;
        } else {
            return fail(QStringLiteral("unexpected extra argument: %1").arg(arg));
        }
    }

    if (opt.archivePath.isEmpty())
        return fail(usage());
    return opt;
}

} // namespace ur
