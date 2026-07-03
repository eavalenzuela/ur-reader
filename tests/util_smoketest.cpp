// Smoke test for the reader-internal utilities and CLI parsing: natural
// sort, stratified sampling, and CliOptions::parse. Pure logic — needs no
// application object and no archive.
//
//   util_smoketest

#include <QString>
#include <QStringList>
#include <QTextStream>
#include <QVector>

#include "app/cli_options.h"
#include "core/natural_sort.h"
#include "core/stratified_sample.h"

int main(int, char**)
{
    QTextStream out(stdout);

    int passed = 0;
    int failed = 0;
    const auto check = [&](const char* what, bool ok) {
        out << (ok ? "  PASS  " : "  FAIL  ") << what << "\n";
        ok ? ++passed : ++failed;
    };

    // --- naturalLess -------------------------------------------------------
    {
        using ur::naturalLess;
        check("natural: page2 < page10",
              naturalLess(QStringLiteral("page2"), QStringLiteral("page10")));
        check("natural: page10 not < page2",
              !naturalLess(QStringLiteral("page10"), QStringLiteral("page2")));
        check("natural: case-insensitive (A2 < a10)",
              naturalLess(QStringLiteral("A2"), QStringLiteral("a10")));
        check("natural: leading zeros equal value, fewer zeros first",
              naturalLess(QStringLiteral("p2"), QStringLiteral("p002")));
        check("natural: prefix sorts first (a < ab)",
              naturalLess(QStringLiteral("a"), QStringLiteral("ab")));
        check("natural: identical strings not less",
              !naturalLess(QStringLiteral("x1"), QStringLiteral("x1")));
        check("natural: number beats longer digit run (9 < 10)",
              naturalLess(QStringLiteral("ch9.png"), QStringLiteral("ch10.png")));
    }

    // --- stratifiedSample --------------------------------------------------
    {
        using ur::stratifiedSample;

        const QVector<int> s = stratifiedSample(100, 5);
        check("sample: spans first index", !s.isEmpty() && s.first() == 0);
        check("sample: spans last index", !s.isEmpty() && s.last() == 99);
        check("sample: requested count", s.size() == 5);
        bool ascending = true;
        for (int i = 1; i < s.size(); ++i)
            ascending = ascending && s[i] > s[i - 1];
        check("sample: strictly ascending", ascending);

        check("sample: total=0 -> empty", stratifiedSample(0, 5).isEmpty());
        check("sample: count=0 -> empty", stratifiedSample(10, 0).isEmpty());
        check("sample: total=1 -> {0}",
              stratifiedSample(1, 5) == QVector<int>{0});
        // Regression: a single sample used to divide by zero.
        check("sample: count=1 -> midpoint",
              stratifiedSample(10, 1) == QVector<int>{4});
        check("sample: count > total collapses without duplicates",
              stratifiedSample(3, 10) == QVector<int>({0, 1, 2}));
    }

    // --- CliOptions::parse -------------------------------------------------
    {
        using ur::CliOptions;
        QString error;

        const auto full = CliOptions::parse(
            {QStringLiteral("ur-reader"), QStringLiteral("book.cbz"),
             QStringLiteral("--page"), QStringLiteral("12"),
             QStringLiteral("--mode=scroll"),
             QStringLiteral("--direction"), QStringLiteral("ltr"),
             QStringLiteral("--session-id"), QStringLiteral("abc")},
            &error);
        check("cli: full command parses", full.has_value());
        if (full) {
            check("cli: positional archive",
                  full->archivePath == QStringLiteral("book.cbz"));
            check("cli: --page value", full->page == 12);
            check("cli: --mode=scroll (equals form)",
                  full->mode == ur::ReadingMode::Scroll);
            check("cli: --direction ltr",
                  full->direction == ur::ReadingDirection::LeftToRight);
            check("cli: --session-id",
                  full->sessionId == QStringLiteral("abc"));
        }

        check("cli: missing archive fails",
              !CliOptions::parse({QStringLiteral("ur-reader")}, &error));
        check("cli: unknown option fails",
              !CliOptions::parse({QStringLiteral("ur-reader"),
                                  QStringLiteral("--bogus")}, &error));
        check("cli: bad --page fails",
              !CliOptions::parse({QStringLiteral("ur-reader"),
                                  QStringLiteral("a.cbz"),
                                  QStringLiteral("--page"),
                                  QStringLiteral("xyz")}, &error));
        check("cli: bad --mode fails",
              !CliOptions::parse({QStringLiteral("ur-reader"),
                                  QStringLiteral("a.cbz"),
                                  QStringLiteral("--mode"),
                                  QStringLiteral("sideways")}, &error));

        const auto help = CliOptions::parse(
            {QStringLiteral("ur-reader"), QStringLiteral("--help")}, &error);
        check("cli: --help parses without an archive",
              help.has_value() && help->showHelp);
        const auto version = CliOptions::parse(
            {QStringLiteral("ur-reader"), QStringLiteral("--version")}, &error);
        check("cli: --version parses without an archive",
              version.has_value() && version->showVersion);
    }

    out << "util smoke test: " << passed << " passed, " << failed << " failed\n";
    return failed == 0 ? 0 : 1;
}
