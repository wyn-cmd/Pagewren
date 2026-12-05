# UI layer: GTK4 + libadwaita. Never includes crengine headers.
find_package(PkgConfig REQUIRED)
pkg_check_modules(ADW REQUIRED IMPORTED_TARGET libadwaita-1)
add_executable(pagewren main.cpp reader.cpp library.cpp pageview.cpp prefs.cpp preferences.cpp annotate.cpp updater.cpp statistics.cpp)
target_link_libraries(pagewren PRIVATE er_core er_engine PkgConfig::ADW)
target_compile_options(pagewren PRIVATE -Wall -Wextra)
