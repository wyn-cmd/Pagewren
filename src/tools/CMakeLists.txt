# Developer tools (no GTK window): render a page to PNG, report layout timings.
find_package(PkgConfig REQUIRED)
pkg_check_modules(CAIRO REQUIRED IMPORTED_TARGET cairo)
add_executable(er-dump dump.cpp)
target_link_libraries(er-dump PRIVATE er_engine PkgConfig::CAIRO)
target_compile_options(er-dump PRIVATE -Wall -Wextra)

add_executable(er-check check.cpp)
target_link_libraries(er-check PRIVATE er_engine)
target_compile_options(er-check PRIVATE -Wall -Wextra)

add_executable(er-define define.cpp)
target_link_libraries(er-define PRIVATE er_core)
target_compile_options(er-define PRIVATE -Wall -Wextra)
