#pragma once

#include <QStringList>

namespace ur {

// Non-interactive subcommands for a launching library (see DESIGN.md
// "The probe contract"). Both run windowless and exit; they let ur-library
// build a catalog without ur-reader ever opening a window — and without the
// library needing to understand any archive format.
//
//   ur-reader --probe <path>                          metadata JSON -> stdout
//   ur-reader --cover <path> --out <png> [--max 512]  write downscaled cover
//
// MODULE: app shell.

enum class SubCommand { None, Probe, Cover };

// Cheap raw-argv scan, run before any Q*Application is constructed, so main()
// can pick the lightest application object: --probe needs no GUI at all
// (QCoreApplication), --cover needs Qt's image plugins (QGuiApplication), and
// the normal launch path needs Widgets (QApplication).
SubCommand detectSubCommand(int argc, char** argv);

// `args` is the application's arguments(). Return the process exit code,
// matching main()'s convention: 0 ok, 1 archive unreadable / no pages,
// 2 bad arguments. Diagnostics go to stderr; --probe writes only JSON to
// stdout, --cover writes only the file, so the library can parse cleanly.
int runProbe(const QStringList& args);
int runCover(const QStringList& args);

} // namespace ur
