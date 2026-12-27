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

# Text search and range helpers on a real book (the sample is local-only, like the azw3 one).
add_executable(er-engine-test engine_test.cpp)
target_link_libraries(er-engine-test PRIVATE er_engine)
target_compile_options(er-engine-test PRIVATE -Wall -Wextra)
if(EXISTS "${CMAKE_SOURCE_DIR}/test-books/pride-prejudice.azw3")
  add_test(NAME engine COMMAND er-engine-test ${CMAKE_SOURCE_DIR}/test-books/pride-prejudice.azw3)
  set_tests_properties(engine PROPERTIES ENVIRONMENT "XDG_CACHE_HOME=${CMAKE_CURRENT_BINARY_DIR}/engine-cache")
endif()

# Links and series, on a small book built from fixtures/links-epub (a zip of the directory, mimetype first).
add_executable(er-links-test links_test.cpp)
target_link_libraries(er-links-test PRIVATE er_engine)
target_compile_options(er-links-test PRIVATE -Wall -Wextra)
add_test(NAME links.fixture
         COMMAND ${CMAKE_COMMAND} -E tar cf ${CMAKE_CURRENT_BINARY_DIR}/links-fixture.epub --format=zip -- mimetype META-INF OEBPS
         WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/fixtures/links-epub)
add_test(NAME links COMMAND er-links-test ${CMAKE_CURRENT_BINARY_DIR}/links-fixture.epub)
set_tests_properties(links.fixture PROPERTIES FIXTURES_SETUP links_epub)
set_tests_properties(links PROPERTIES FIXTURES_REQUIRED links_epub)

# Series from EPUB metadata: Calibre's (the links fixture), EPUB 3 belongs-to-collection with a decimal position, a
# collection with no position, and a book with neither.
add_executable(er-series-test series_test.cpp)
target_link_libraries(er-series-test PRIVATE er_engine)
target_compile_options(er-series-test PRIVATE -Wall -Wextra)
foreach(fixture series3 collection plain nospine)
  add_test(NAME series.${fixture}.fixture
           COMMAND ${CMAKE_COMMAND} -E tar cf ${CMAKE_CURRENT_BINARY_DIR}/${fixture}-fixture.epub --format=zip -- mimetype META-INF OEBPS
           WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/fixtures/${fixture}-epub)
  set_tests_properties(series.${fixture}.fixture PROPERTIES FIXTURES_SETUP series_${fixture})
endforeach()
add_test(NAME series.calibre COMMAND er-series-test ${CMAKE_CURRENT_BINARY_DIR}/links-fixture.epub "Fixture Saga" 3)
set_tests_properties(series.calibre PROPERTIES FIXTURES_REQUIRED links_epub)
add_test(NAME series.epub3 COMMAND er-series-test ${CMAKE_CURRENT_BINARY_DIR}/series3-fixture.epub "The Wayfarer Cycle" 1.5)
set_tests_properties(series.epub3 PROPERTIES FIXTURES_REQUIRED series_series3)
add_test(NAME series.collection COMMAND er-series-test ${CMAKE_CURRENT_BINARY_DIR}/collection-fixture.epub "Loose Collection" 0)
set_tests_properties(series.collection PROPERTIES FIXTURES_REQUIRED series_collection)
add_test(NAME series.none COMMAND er-series-test ${CMAKE_CURRENT_BINARY_DIR}/plain-fixture.epub "" 0)
set_tests_properties(series.none PROPERTIES FIXTURES_REQUIRED series_plain)

# readInfo's metadata-only load against a full open, on a good book and on one with an empty spine.
add_executable(er-info-test info_test.cpp)
target_link_libraries(er-info-test PRIVATE er_engine)
target_compile_options(er-info-test PRIVATE -Wall -Wextra)
add_test(NAME info COMMAND er-info-test ${CMAKE_CURRENT_BINARY_DIR}/links-fixture.epub ${CMAKE_CURRENT_BINARY_DIR}/nospine-fixture.epub)
set_tests_properties(info PROPERTIES FIXTURES_REQUIRED "links_epub;series_nospine")

add_executable(er-define define.cpp)
target_link_libraries(er-define PRIVATE er_core)
target_compile_options(er-define PRIVATE -Wall -Wextra)
