# Core layer: library index, reading state, bookmarks, settings. No GTK, no crengine.
add_library(er_core STATIC version.cpp)
target_include_directories(er_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_options(er_core PRIVATE -Wall -Wextra)
