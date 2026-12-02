cmake_minimum_required(VERSION 3.20)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "build type")
endif()
project(pagewren VERSION 0.5.0 LANGUAGES C CXX)

include(GNUInstallDirs)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# crengine (static, EPUB only). Its CMake expects to be the top-level project,
# so point its module path at its own cmake/ directory first.
list(APPEND CMAKE_MODULE_PATH ${CMAKE_CURRENT_SOURCE_DIR}/third_party/crengine/cmake)
set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
set(ANTIWORD off CACHE STRING "" FORCE)
set(CHMLIB off CACHE STRING "" FORCE)

# Pin crengine's optional features so RPM and DEB builds depend on the same set
# of system libraries regardless of what the build machine happens to have.
# (crengine otherwise auto-detects these; see packaging/README.md.)
set(FREETYPE   ON  CACHE STRING "" FORCE)
set(FONTCONFIG OFF CACHE STRING "" FORCE)  # the engine links fontconfig itself
set(FRIBIDI    ON  CACHE STRING "" FORCE)
set(HARFBUZZ   ON  CACHE STRING "" FORCE)
set(LIBJPEG    ON  CACHE STRING "" FORCE)
set(LIBPNG     ON  CACHE STRING "" FORCE)
set(GIF        ON  CACHE STRING "" FORCE)
set(LIBUNIBREAK ON CACHE STRING "" FORCE)
set(LIBWEBP    ON  CACHE STRING "" FORCE)
set(UTF8PROC   ON  CACHE STRING "" FORCE)
set(ZLIB       ON  CACHE STRING "" FORCE)
set(MD4C       OFF CACHE STRING "" FORCE)  # Markdown, not used by EPUB
set(LUNASVG    OFF CACHE STRING "" FORCE)  # SVG images keep crengine's built-in handling
set(NANOSVG    OFF CACHE STRING "" FORCE)
set(SRELL      OFF CACHE STRING "" FORCE)
set(ZSTD       OFF CACHE STRING "" FORCE)
set(MATHML     OFF CACHE STRING "" FORCE)

add_subdirectory(third_party/crengine EXCLUDE_FROM_ALL)
# crengine generates crsetup.h into its build dir but only exposes it PRIVATE.
target_include_directories(crengine PUBLIC ${CMAKE_CURRENT_BINARY_DIR}/third_party/crengine)

enable_testing()
add_subdirectory(src/core)
add_subdirectory(src/engine)
add_subdirectory(src/ui)
add_subdirectory(src/tools)

# Installed layout (prefix-relative, so packages, /usr/local installs and
# `cmake --install --prefix ...` staging all work).
install(TARGETS pagewren RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})

install(FILES data/io.github.wyn-cmd.Pagewren.desktop
        DESTINATION ${CMAKE_INSTALL_DATADIR}/applications)
install(FILES data/io.github.wyn-cmd.Pagewren.metainfo.xml
        DESTINATION ${CMAKE_INSTALL_DATADIR}/metainfo)
install(FILES data/icons/hicolor/scalable/apps/io.github.wyn-cmd.Pagewren.svg
        DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/scalable/apps)

# crengine reads this stylesheet at runtime; it is data, not a build artifact.
install(FILES third_party/crengine/cr3gui/data/epub.css
        DESTINATION ${CMAKE_INSTALL_DATADIR}/pagewren)
