cmake_minimum_required(VERSION 3.21)
project(ur-reader CXX)

# --- Build --------------------------------------------------------------------
# Each module is a static library. The GUI-free half (core, archive, model,
# decode) is aggregated as ur::comic-core so a headless consumer -- the unbound
# reading server -- can link the archive reader and the bounded image decoder
# without pulling in Qt6::Widgets. The app half (session, view, app) builds the
# ur-reader executable exactly as before.
#
# Options (both stay OFF inside a consumer's build unless asked for):
#   UR_READER_BUILD_APP     the GUI reader executable + session/view/app modules
#                           (default: ON when ur-reader is the top-level project)
#   UR_READER_BUILD_TESTS   per-module smoke tests + CTest wiring
#                           (default: follows UR_READER_BUILD_APP)
#
# A headless consumer does:
#     set(UR_READER_BUILD_APP OFF)
#     add_subdirectory(../ur-reader)
#     target_link_libraries(my-target PRIVATE ur::comic-core)
# and needs no Qt6::Widgets installed at all.
# -------------------------------------------------------------------------------

# Re-entrancy guard, matching ur-core: a super-project that pulls in both this
# and another consumer of the same sibling directory would otherwise fail with
# "target already exists".
if(TARGET ur-comic-core)
    return()
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)

option(UR_READER_BUILD_APP   "Build the ur-reader GUI executable"
       ${PROJECT_IS_TOP_LEVEL})
option(UR_READER_BUILD_TESTS "Build the ur-reader smoke tests"
       ${UR_READER_BUILD_APP})

# Widgets is an app-only dependency; a headless build must not require it.
if(UR_READER_BUILD_APP)
    find_package(Qt6 REQUIRED COMPONENTS Core Gui Widgets)
else()
    find_package(Qt6 REQUIRED COMPONENTS Core Gui)
endif()

find_package(PkgConfig REQUIRED)
pkg_check_modules(LIBARCHIVE REQUIRED IMPORTED_TARGET libarchive)

# --- ur-core: the shared contract (book id + progress schema + types) --------
# Lives in a sibling directory and is shared with ur-ebooks and ur-library.
# Qt6::Core only, no GUI. See ../ur-core.
#
# Guarded at the *call site*, not inside ur-core. Its own `if(TARGET ur-core)`
# guard cannot help here: add_subdirectory() rejects a binary directory that is
# already in use before the child CMakeLists is ever read. A consumer linking
# both ur::comic-core and ur::epub-core adds this same sibling twice, so
# without this the server cannot configure at all.
if(NOT TARGET ur-core)
    add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../ur-core ${CMAKE_BINARY_DIR}/ur-core)
endif()

# =============================================================================
# ur::comic-core -- the GUI-free half. Qt6::Core + Qt6::Gui only; Gui is used
# solely for QImage/QImageReader in the decode module.
# =============================================================================

# --- util: reader-internal helpers, zero project dependencies ----------------
add_library(ur-util STATIC
    src/core/natural_sort.cpp
    src/core/stratified_sample.cpp
)
target_include_directories(ur-util PUBLIC src)
target_link_libraries(ur-util PUBLIC Qt6::Core)

# --- archive: libarchive wrapper, no GUI -------------------------------------
add_library(ur-archive STATIC
    src/archive/comic_archive.cpp
)
target_link_libraries(ur-archive
    PUBLIC  ur-util ur-core
    PRIVATE PkgConfig::LIBARCHIVE
)

# --- model: page list, spread + reading-mode detection, no GUI ---------------
add_library(ur-model STATIC
    src/model/page.cpp
    src/model/book.cpp
    src/model/comic_info.cpp
)
target_link_libraries(ur-model PUBLIC ur-archive)

# --- decode: threaded image decode + memory-budgeted LRU cache ---------------
add_library(ur-decode STATIC
    src/decode/page_cache.cpp
    src/decode/auto_trim.cpp
    src/decode/decode_service.cpp
    src/decode/thumbnail_service.cpp
)
target_link_libraries(ur-decode PUBLIC ur-model Qt6::Gui)

# --- the aggregate a headless consumer links --------------------------------
add_library(ur-comic-core INTERFACE)
add_library(ur::comic-core ALIAS ur-comic-core)
target_link_libraries(ur-comic-core INTERFACE ur-util ur-archive ur-model ur-decode)

# --- probe: the non-interactive --probe / --cover contract -------------------
# Built whether or not the desktop app is, because it is not app shell -- it is
# the implementation of the CLI contract in ../ur-core/CLI_CONTRACT.md, and the
# unbound server spawns a helper built from exactly these objects. One
# implementation means the desktop reader and the server can never drift on the
# contract they both have to honour.
#
# Qt6::Gui (not Widgets) only, for QImageReader/QImage in --cover.
add_library(ur-comic-probe STATIC src/app/probe.cpp)
add_library(ur::comic-probe ALIAS ur-comic-probe)
target_link_libraries(ur-comic-probe PUBLIC ur-comic-core Qt6::Gui)

# =============================================================================
# The desktop app. Everything below needs Qt6::Widgets.
# =============================================================================

if(UR_READER_BUILD_APP)
    # --- session: global config (no GUI widgets) -----------------------------
    # Book identity and the progress-file schema live in the shared ur-core;
    # ur-session links it PUBLIC so consumers (ur-app, tests) still see both.
    add_library(ur-session STATIC
        src/session/app_config.cpp
    )
    target_include_directories(ur-session PUBLIC src)
    target_link_libraries(ur-session PUBLIC ur-core Qt6::Gui)

    # --- view: QGraphicsView reading widgets (paged + scroll) ----------------
    add_library(ur-view STATIC
        src/view/reader_view.cpp
        src/view/paged_view.cpp
        src/view/scroll_view.cpp
    )
    target_link_libraries(ur-view PUBLIC ur-decode Qt6::Widgets)

    # --- app: CLI, mode resolution, chrome, main window ----------------------
    add_library(ur-app STATIC
        src/app/cli_options.cpp
        src/app/mode_resolver.cpp
        src/app/chrome_controller.cpp
        src/app/hover_scrubber.cpp
        src/app/scrubber_preview.cpp
        src/app/main_window.cpp
    )
    target_link_libraries(ur-app PUBLIC ur-view ur-session ur-comic-probe)

    # --- the reader executable ----------------------------------------------
    add_executable(ur-reader src/app/main.cpp)
    target_link_libraries(ur-reader PRIVATE ur-app)

    install(TARGETS ur-reader RUNTIME DESTINATION bin)
endif()

# --- smoke tests -------------------------------------------------------------
# Pure-logic checks (natural sort, sampling, CLI parsing). Links ur-app for
# CliOptions but constructs no application object.
if(UR_READER_BUILD_TESTS)
    if(NOT UR_READER_BUILD_APP)
        message(FATAL_ERROR
            "UR_READER_BUILD_TESTS requires UR_READER_BUILD_APP: the smoke tests "
            "cover the app modules and drive the ur-reader executable.")
    endif()

    add_executable(util_smoketest tests/util_smoketest.cpp)
    target_link_libraries(util_smoketest PRIVATE ur-app)

    add_executable(archive_smoketest tests/archive_smoketest.cpp)
    target_link_libraries(archive_smoketest PRIVATE ur-archive)

    add_executable(model_smoketest tests/model_smoketest.cpp)
    target_link_libraries(model_smoketest PRIVATE ur-model)

    add_executable(cache_smoketest tests/cache_smoketest.cpp)
    target_link_libraries(cache_smoketest PRIVATE ur-decode)

    # Hostile-archive regressions. Generates its own fixtures into a temp dir --
    # decompression bombs and lying headers do not belong in test_data/.
    add_executable(security_smoketest tests/security_smoketest.cpp)
    target_link_libraries(security_smoketest PRIVATE ur-decode)

    add_executable(decode_smoketest tests/decode_smoketest.cpp)
    target_link_libraries(decode_smoketest PRIVATE ur-decode)

    add_executable(session_smoketest tests/session_smoketest.cpp)
    target_link_libraries(session_smoketest PRIVATE ur-session)

    add_executable(view_smoketest tests/view_smoketest.cpp)
    target_link_libraries(view_smoketest PRIVATE ur-view)

    add_executable(app_smoketest tests/app_smoketest.cpp)
    target_link_libraries(app_smoketest PRIVATE ur-app)

    # Drives the real ur-reader binary via QProcess, so it just needs Qt Gui and
    # the executable built first.
    add_executable(probe_smoketest tests/probe_smoketest.cpp)
    target_link_libraries(probe_smoketest PRIVATE Qt6::Gui)
    add_dependencies(probe_smoketest ur-reader)

    # --- ctest ---------------------------------------------------------------
    # The smoke tests were built but never registered, so `ctest` ran nothing.
    # The GUI ones need Qt's offscreen platform; all of them get a scratch HOME
    # and XDG dirs so a test run can never touch the real progress files.
    enable_testing()

    set(_ur_test_home "${CMAKE_CURRENT_BINARY_DIR}/test-home")
    file(MAKE_DIRECTORY "${_ur_test_home}")
    set(_ur_test_env
        "HOME=${_ur_test_home}"
        "XDG_DATA_HOME=${_ur_test_home}/.local/share"
        "XDG_CONFIG_HOME=${_ur_test_home}/.config"
        "XDG_CACHE_HOME=${_ur_test_home}/.cache"
        "QT_QPA_PLATFORM=offscreen"
    )
    set(_ur_sample "${CMAKE_CURRENT_SOURCE_DIR}/test_data/sample.cbz")

    # Format-sensitive tests run against EVERY archive fixture, not just the
    # cbz. sample.cb7 and sample.cbt had been sitting in test_data/ unexercised
    # since they were added, because only the cbz path was ever passed in.
    #
    # test_data/local/ is gitignored and normally empty: it is where formats we
    # cannot synthesise go. RAR needs a nonfree compressor, so there is no
    # checked-in sample.cbr; drop a real one into local/ and it is picked up
    # automatically. A checkout without it simply runs fewer tests.
    file(GLOB _ur_samples
         "${CMAKE_CURRENT_SOURCE_DIR}/test_data/sample*.cbz"
         "${CMAKE_CURRENT_SOURCE_DIR}/test_data/sample*.cb7"
         "${CMAKE_CURRENT_SOURCE_DIR}/test_data/sample*.cbt"
         "${CMAKE_CURRENT_SOURCE_DIR}/test_data/sample*.cbr"
         "${CMAKE_CURRENT_SOURCE_DIR}/test_data/local/*.cbz"
         "${CMAKE_CURRENT_SOURCE_DIR}/test_data/local/*.cb7"
         "${CMAKE_CURRENT_SOURCE_DIR}/test_data/local/*.cbt"
         "${CMAKE_CURRENT_SOURCE_DIR}/test_data/local/*.cbr"
         "${CMAKE_CURRENT_SOURCE_DIR}/test_data/local/*.zip"
         "${CMAKE_CURRENT_SOURCE_DIR}/test_data/local/*.rar")

    set(_ur_tests "")
    foreach(_s IN LISTS _ur_samples)
        get_filename_component(_sn "${_s}" NAME)
        string(MAKE_C_IDENTIFIER "${_sn}" _sid)
        foreach(_t archive model decode probe)
            add_test(NAME ${_t}.${_sid} COMMAND ${_t}_smoketest "${_s}")
            list(APPEND _ur_tests ${_t}.${_sid})
        endforeach()
    endforeach()

    # Not format-dependent: these parse CLI, config and widgets, and only need
    # one archive to exist. Keep them on the canonical cbz.
    foreach(_t util session view app)
        add_test(NAME ${_t} COMMAND ${_t}_smoketest "${_ur_sample}")
        list(APPEND _ur_tests ${_t})
    endforeach()

    # Self-contained: build their own fixtures, take no path.
    add_test(NAME cache COMMAND cache_smoketest)
    add_test(NAME security COMMAND security_smoketest)
    list(APPEND _ur_tests cache security)

    set_tests_properties(${_ur_tests} PROPERTIES ENVIRONMENT "${_ur_test_env}")
endif()
