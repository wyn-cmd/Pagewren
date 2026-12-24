# Core layer: library index, reading state, bookmarks, settings. No GTK, no crengine.
find_package(PkgConfig REQUIRED)
pkg_check_modules(SQLITE REQUIRED IMPORTED_TARGET sqlite3)

find_package(ZLIB REQUIRED)

add_library(er_core STATIC version.cpp store.cpp dict.cpp kf8.cpp cbz.cpp update.cpp export.cpp)
# The version comes from project(), so a release bump cannot leave a stale string behind.
target_compile_definitions(er_core PRIVATE ER_VERSION="${PROJECT_VERSION}")
target_include_directories(er_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(er_core PUBLIC ZLIB::ZLIB PRIVATE PkgConfig::SQLITE)
target_compile_options(er_core PRIVATE -Wall -Wextra)

add_executable(er-store-test store_test.cpp)
target_link_libraries(er-store-test PRIVATE er_core PkgConfig::SQLITE)
target_compile_options(er-store-test PRIVATE -Wall -Wextra)
add_test(NAME store COMMAND er-store-test)

add_executable(er-update-test update_test.cpp)
target_link_libraries(er-update-test PRIVATE er_core)
target_compile_options(er-update-test PRIVATE -Wall -Wextra)
add_test(NAME update COMMAND er-update-test)

add_executable(er-export-test export_test.cpp)
target_link_libraries(er-export-test PRIVATE er_core)
target_compile_options(er-export-test PRIVATE -Wall -Wextra)
add_test(NAME export COMMAND er-export-test)

add_executable(er-dict-test dict_test.cpp)
target_link_libraries(er-dict-test PRIVATE er_core ZLIB::ZLIB)
target_compile_options(er-dict-test PRIVATE -Wall -Wextra)
add_test(NAME dict COMMAND er-dict-test)

add_executable(er-kf8-test kf8_test.cpp)
target_link_libraries(er-kf8-test PRIVATE er_core)
target_compile_options(er-kf8-test PRIVATE -Wall -Wextra)
add_test(NAME kf8 COMMAND er-kf8-test)

add_executable(er-cbz-test cbz_test.cpp)
target_link_libraries(er-cbz-test PRIVATE er_core ZLIB::ZLIB)
target_compile_options(er-cbz-test PRIVATE -Wall -Wextra)
add_test(NAME cbz COMMAND er-cbz-test)
