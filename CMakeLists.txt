cmake_minimum_required(VERSION 3.21)
project(ur-reader CXX)

# --- Build --------------------------------------------------------------------
# Each module is a static library; the app module links them into the
# ur-reader executable. All modules are implemented: core, archive, model,
# decode, session, view, app. Per-module smoke tests are built alongside.
# -------------------------------------------------------------------------------

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)

find_package(Qt6 REQUIRED COMPONENTS Core Gui Widgets)

find_package(PkgConfig REQUIRED)
pkg_check_modules(LIBARCHIVE REQUIRED IMPORTED_TARGET libarchive)

# --- ur-core: the shared contract (book id + progress schema + types) --------
# Lives in a sibling directory and is shared with ur-ebooks and ur-library.
# Qt6::Core only, no GUI. See ../ur-core.
add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../ur-core ${CMAKE_BINARY_DIR}/ur-core)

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

# --- session: global config (no GUI widgets) ---------------------------------
# Book identity and the progress-file schema now live in the shared ur-core;
# ur-session links it PUBLIC so consumers (ur-app, tests) still see both.
add_library(ur-session STATIC
    src/session/app_config.cpp
)
target_include_directories(ur-session PUBLIC src)
target_link_libraries(ur-session PUBLIC ur-core Qt6::Gui)

# --- view: QGraphicsView reading widgets (paged + scroll) --------------------
add_library(ur-view STATIC
    src/view/reader_view.cpp
    src/view/paged_view.cpp
    src/view/scroll_view.cpp
)
target_link_libraries(ur-view PUBLIC ur-decode Qt6::Widgets)

# --- app: CLI, mode resolution, chrome, main window --------------------------
add_library(ur-app STATIC
    src/app/cli_options.cpp
    src/app/mode_resolver.cpp
    src/app/chrome_controller.cpp
    src/app/hover_scrubber.cpp
    src/app/scrubber_preview.cpp
    src/app/probe.cpp
    src/app/main_window.cpp
)
target_link_libraries(ur-app PUBLIC ur-view ur-session)

# --- the reader executable ---------------------------------------------------
add_executable(ur-reader src/app/main.cpp)
target_link_libraries(ur-reader PRIVATE ur-app)

install(TARGETS ur-reader RUNTIME DESTINATION bin)

# --- smoke tests -------------------------------------------------------------
# Pure-logic checks (natural sort, sampling, CLI parsing). Links ur-app for
# CliOptions but constructs no application object.
add_executable(util_smoketest tests/util_smoketest.cpp)
target_link_libraries(util_smoketest PRIVATE ur-app)

add_executable(archive_smoketest tests/archive_smoketest.cpp)
target_link_libraries(archive_smoketest PRIVATE ur-archive)

add_executable(model_smoketest tests/model_smoketest.cpp)
target_link_libraries(model_smoketest PRIVATE ur-model)

add_executable(cache_smoketest tests/cache_smoketest.cpp)
target_link_libraries(cache_smoketest PRIVATE ur-decode)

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
