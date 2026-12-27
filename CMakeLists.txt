cmake_minimum_required(VERSION 3.20)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "build type")
endif()
project(pagewren VERSION 0.9.6.2 LANGUAGES C CXX)

include(GNUInstallDirs)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# WordNet as a StarDict dictionary for the Define action (optional). Point this at the "dict" folder of an
# unpacked WordNet 3.0; see data/wordnet/README.md. Without it nothing is built or installed.
set(PAGEWREN_WORDNET_DIR "" CACHE PATH "WordNet 3.0 dict directory; if set, a StarDict WordNet is built and installed")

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
set(LUNASVG    OFF CACHE STRING "" FORCE)  # needs a crengine-specific fork, not the distribution's lunasvg
# SVG images: NanoSVG is two headers, vendored in third_party/nanosvg, so there is no runtime dependency.
set(NANOSVG    ON  CACHE STRING "" FORCE)
set(NANOSVG_ROOT ${CMAKE_CURRENT_SOURCE_DIR}/third_party/nanosvg CACHE PATH "" FORCE)
set(SRELL      OFF CACHE STRING "" FORCE)
set(ZSTD       OFF CACHE STRING "" FORCE)
set(MATHML     OFF CACHE STRING "" FORCE)

add_subdirectory(third_party/crengine EXCLUDE_FROM_ALL)
# crengine generates crsetup.h into its build dir but only exposes it PRIVATE.
target_include_directories(crengine PUBLIC ${CMAKE_CURRENT_BINARY_DIR}/third_party/crengine)

# UI frontend selection: GTK4 (default), Cuttlefish (CutefishToolkit), or Both.
set(PAGEWREN_FRONTEND "GTK4" CACHE STRING "UI frontend to build (GTK4, Cuttlefish, or Both)")
set_property(CACHE PAGEWREN_FRONTEND PROPERTY STRINGS GTK4 Cuttlefish Both)

enable_testing()
add_subdirectory(src/core)
add_subdirectory(src/engine)
if(PAGEWREN_FRONTEND STREQUAL "GTK4" OR PAGEWREN_FRONTEND STREQUAL "Both")
  add_subdirectory(src/ui)
endif()
if(PAGEWREN_FRONTEND STREQUAL "Cuttlefish" OR PAGEWREN_FRONTEND STREQUAL "Both")
  add_subdirectory(src/ui_cuttlefish)
endif()
add_subdirectory(src/tools)

# Installed layout (prefix-relative, so packages, /usr/local installs and
# `cmake --install --prefix ...` staging all work).
if(TARGET pagewren)
  install(TARGETS pagewren RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
  install(FILES data/io.github.wyn-cmd.Pagewren.desktop
          DESTINATION ${CMAKE_INSTALL_DATADIR}/applications)
endif()
if(TARGET pagewren-cuttlefish)
  install(TARGETS pagewren-cuttlefish RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
  install(FILES data/io.github.wyn-cmd.Pagewren.Cuttlefish.desktop
          DESTINATION ${CMAKE_INSTALL_DATADIR}/applications)
endif()

install(FILES data/io.github.wyn-cmd.Pagewren.metainfo.xml
        DESTINATION ${CMAKE_INSTALL_DATADIR}/metainfo)
install(FILES data/icons/hicolor/scalable/apps/io.github.wyn-cmd.Pagewren.svg
        DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/scalable/apps)
if(PAGEWREN_WORDNET_DIR)
  find_package(Python3 REQUIRED COMPONENTS Interpreter)
  set(_wn_out ${CMAKE_CURRENT_BINARY_DIR}/wordnet)
  set(_wn_files ${_wn_out}/wordnet.ifo ${_wn_out}/wordnet.idx ${_wn_out}/wordnet.dict.dz ${_wn_out}/wordnet.syn)
  add_custom_command(
    OUTPUT ${_wn_files}
    COMMAND ${Python3_EXECUTABLE} -I ${CMAKE_CURRENT_SOURCE_DIR}/data/wordnet/make-stardict.py
            ${PAGEWREN_WORDNET_DIR} ${_wn_out}
    DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/data/wordnet/make-stardict.py ${PAGEWREN_WORDNET_DIR}/data.noun
    COMMENT "Building the WordNet StarDict dictionary")
  add_custom_target(wordnet ALL DEPENDS ${_wn_files})
  install(FILES ${_wn_files} data/wordnet/LICENSE
          DESTINATION ${CMAKE_INSTALL_DATADIR}/pagewren/dictionaries/wordnet)
endif()

# PNG fallbacks for environments that do not read scalable icons.
foreach(_px 128 256)
  install(FILES data/icons/hicolor/${_px}x${_px}/apps/io.github.wyn-cmd.Pagewren.png
          DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/${_px}x${_px}/apps)
endforeach()

# crengine reads this stylesheet at runtime; it is data, not a build artifact.
install(FILES third_party/crengine/cr3gui/data/epub.css
        DESTINATION ${CMAKE_INSTALL_DATADIR}/pagewren)
# Hyphenation dictionaries (crengine .pattern files, one per language), loaded at runtime from hyph/.
install(DIRECTORY third_party/crengine/cr3gui/data/hyph
        DESTINATION ${CMAKE_INSTALL_DATADIR}/pagewren)
