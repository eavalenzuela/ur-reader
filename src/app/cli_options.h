#pragma once

#include <QString>
#include <QStringList>
#include <optional>
#include "core/types.h"

namespace ur {

// Single source of truth for the app version (printed by --version).
inline constexpr const char* kVersion = "1.1.0";

// Parsed command line. See DESIGN.md "Launch (Library -> Reader)":
//
//   ur-reader <archive-path> [--page N] [--mode paged|scroll]
//             [--direction rtl|ltr] [--session-id <uuid>]
//
// MODULE: app shell.
struct CliOptions {
    QString archivePath;                          // required positional

    std::optional<int>              page;         // --page
    std::optional<ReadingMode>      mode;         // --mode
    std::optional<ReadingDirection> direction;    // --direction
    // --session-id. PARSED AND DELIBERATELY UNUSED: the progress schema has
    // no session field, so there is nothing to correlate a launch with. The
    // option is still accepted (a library that always passes one must not be
    // rejected) and is kept here so the value is at least inspectable.
    QString                         sessionId;

    bool showHelp = false;                        // --help / -h: print + exit 0
    bool showVersion = false;                     // --version: print + exit 0

    // Parses argv. On error sets `error` and returns std::nullopt. When
    // showHelp/showVersion is set the remaining options are unvalidated —
    // callers should print and exit before using them.
    static std::optional<CliOptions> parse(const QStringList& args, QString* error);

    // The full usage text, shared by --help and the bad-arguments error.
    static QString usage();
};

} // namespace ur
