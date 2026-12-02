# Engine adapter: the only layer that may include crengine headers.
# crengine's public headers pull in these libraries' headers, so their include
# paths are needed here (they stay PRIVATE: the UI layer never sees them).
find_package(PkgConfig REQUIRED)
pkg_check_modules(CRE_HDRS REQUIRED IMPORTED_TARGET harfbuzz freetype2 fribidi)
pkg_check_modules(FONTCONFIG REQUIRED IMPORTED_TARGET fontconfig)

add_library(er_engine STATIC engine.cpp)
target_include_directories(er_engine PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(er_engine PUBLIC er_core PRIVATE crengine PkgConfig::CRE_HDRS PkgConfig::FONTCONFIG)
# TEMPORARY (milestone 5 handles install paths): stylesheet is read from the crengine checkout.
target_compile_definitions(er_engine PRIVATE ER_CSS_DIR="${CMAKE_SOURCE_DIR}/third_party/crengine/cr3gui/data")
# crengine's headers trigger -Wextra noise that is not ours to fix.
target_compile_options(er_engine PRIVATE -Wall -Wextra -Wno-unused-parameter)
