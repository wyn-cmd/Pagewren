# Developer tools (no GTK window): render a page to PNG, report layout timings.
find_package(PkgConfig REQUIRED)
pkg_check_modules(CAIRO REQUIRED IMPORTED_TARGET cairo)
add_executable(er-dump dump.cpp)
target_link_libraries(er-dump PRIVATE er_engine PkgConfig::CAIRO)
target_compile_options(er-dump PRIVATE -Wall -Wextra)

add_executable(er-check check.cpp)
target_link_libraries(er-check PRIVATE er_engine)
target_compile_options(er-check PRIVATE -Wall -Wextra)

add_executable(er-kf8 kf8.cpp)
target_link_libraries(er-kf8 PRIVATE er_core)
target_compile_options(er-kf8 PRIVATE -Wall -Wextra)

# The AZW3 (KF8) path: convert, open, restore positions, TOC. Uses a throw-away cache directory.
# The sample book is a local-only fixture (test-books/ is ignored), so skip it when absent.
if(EXISTS "${CMAKE_SOURCE_DIR}/test-books/pride-prejudice.azw3")
  add_test(NAME azw3 COMMAND er-check ${CMAKE_SOURCE_DIR}/test-books/pride-prejudice.azw3)
  set_tests_properties(azw3 PROPERTIES ENVIRONMENT "XDG_CACHE_HOME=${CMAKE_CURRENT_BINARY_DIR}/azw3-cache")
endif()

add_executable(er-define define.cpp)
target_link_libraries(er-define PRIVATE er_core)
target_compile_options(er-define PRIVATE -Wall -Wextra)
