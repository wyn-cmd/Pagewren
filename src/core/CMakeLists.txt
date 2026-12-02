# Core layer: library index, reading state, bookmarks, settings. No GTK, no crengine.
find_package(PkgConfig REQUIRED)
pkg_check_modules(SQLITE REQUIRED IMPORTED_TARGET sqlite3)

add_library(er_core STATIC version.cpp store.cpp)
target_include_directories(er_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(er_core PRIVATE PkgConfig::SQLITE)
target_compile_options(er_core PRIVATE -Wall -Wextra)

add_executable(er-store-test store_test.cpp)
target_link_libraries(er-store-test PRIVATE er_core PkgConfig::SQLITE)
target_compile_options(er-store-test PRIVATE -Wall -Wextra)
add_test(NAME store COMMAND er-store-test)
