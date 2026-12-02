# Developer tools (no GTK window): render a page to PNG, report layout timings.
find_package(PkgConfig REQUIRED)
pkg_check_modules(CAIRO REQUIRED IMPORTED_TARGET cairo)
add_executable(er-dump dump.cpp)
target_link_libraries(er-dump PRIVATE er_engine PkgConfig::CAIRO)
target_compile_options(er-dump PRIVATE -Wall -Wextra)
