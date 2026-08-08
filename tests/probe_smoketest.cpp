// Smoke test for the --probe / --cover subcommands. Runs the real ur-reader
// binary (found next to this test in the build dir) via QProcess, so it
// exercises the full contract a library depends on: argv handling, the
// application-object selection, exit codes, and stdout. Runs headless via
// Qt's offscreen platform.
//
//   probe_smoketest <archive-path>

#include <QGuiApplication>
#include <QImage>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QTemporaryDir>
#include <QTextStream>

namespace {

struct Run {
    int        code = -1;
    QByteArray out;
};

Run run(const QString& exe, const QStringList& args)
{
    QProcess p;
    p.setProcessEnvironment([] {
        auto env = QProcessEnvironment::systemEnvironment();
        env.insert(QStringLiteral("QT_QPA_PLATFORM"), QStringLiteral("offscreen"));
        return env;
    }());
    p.start(exe, args);
    Run r;
    if (!p.waitForFinished(15000))
        return r;
    r.code = p.exitCode();
    r.out = p.readAllStandardOutput();
    return r;
}

} // namespace

int main(int argc, char** argv)
{
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QGuiApplication app(argc, argv);

    QTextStream out(stdout);
    QTextStream err(stderr);

    const QStringList args = app.arguments();
    if (args.size() < 2) {
        err << "usage: probe_smoketest <archive-path>\n";
        return 2;
    }
    const QString path = args.at(1);
    const QString exe =
        QCoreApplication::applicationDirPath() + QStringLiteral("/ur-reader");

    QTemporaryDir tmp;
    if (!tmp.isValid()) {
        err << "could not create temp dir\n";
        return 1;
    }

    int passed = 0, failed = 0;
    const auto check = [&](const char* what, bool ok) {
        (ok ? passed : failed)++;
        out << (ok ? "  PASS  " : "  FAIL  ") << what << "\n";
    };

    // --- --probe: valid JSON with the contract fields -----------------------
    const Run probe = run(exe, {QStringLiteral("--probe"), path});
    check("--probe exit 0", probe.code == 0);
    const QJsonDocument doc = QJsonDocument::fromJson(probe.out);
    const QJsonObject obj = doc.object();
    check("--probe emits a JSON object", doc.isObject() && !obj.isEmpty());
    check("--probe id is a p1: hash",
          obj.value("id").toString().startsWith(QLatin1String("p1:")));
    check("--probe page_count > 0", obj.value("page_count").toInt() > 0);
    check("--probe kind == comic",
          obj.value("kind").toString() == QLatin1String("comic"));
    check("--probe has title", !obj.value("title").toString().isEmpty());
    check("--probe has series key", obj.contains("series"));
    check("--probe has volume key", obj.contains("volume"));

    // The '=' form: detectSubCommand() accepts it, so the argument parser has
    // to as well. It used to be detected and then rejected as "missing <path>".
    const Run probeEq = run(exe, {QStringLiteral("--probe=") + path});
    check("--probe=<path> exit 0", probeEq.code == 0);
    check("--probe=<path> emits the same JSON as --probe <path>",
          !probeEq.out.isEmpty() && probeEq.out == probe.out);

    // --- --cover: writes a downscaled PNG within the size bound -------------
    const QString coverPath = tmp.filePath(QStringLiteral("cover.png"));
    const Run cover = run(exe, {QStringLiteral("--cover"), path,
                                QStringLiteral("--out"), coverPath,
                                QStringLiteral("--max"), QStringLiteral("256")});
    check("--cover exit 0", cover.code == 0);
    const QImage img(coverPath);
    check("--cover wrote a non-null image", !img.isNull());
    check("--cover honors --max 256", img.width() <= 256 && img.height() <= 256);

    // --- error paths --------------------------------------------------------
    check("--probe bad path -> exit 1",
          run(exe, {QStringLiteral("--probe"),
                    tmp.filePath(QStringLiteral("nope.cbz"))}).code == 1);
    check("--probe missing path -> exit 2",
          run(exe, {QStringLiteral("--probe")}).code == 2);
    check("--cover missing --out -> exit 2",
          run(exe, {QStringLiteral("--cover"), path}).code == 2);

    out << "probe smoke test: " << passed << " passed, " << failed
        << " failed\n";
    return failed == 0 ? 0 : 1;
}
