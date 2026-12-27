# UI layer: Cuttlefish (CutefishToolkit). Never includes crengine headers.
find_package(CutefishToolkit REQUIRED)

add_executable(pagewren-cuttlefish
  main.cpp
  prefs.cpp
  preferences.cpp
  pageview.cpp
  statistics.cpp
  updater.cpp
  library.cpp
  reader.cpp
)

set_target_properties(pagewren-cuttlefish PROPERTIES
  CXX_STANDARD 20
  CXX_STANDARD_REQUIRED ON
  CXX_EXTENSIONS OFF
)

target_link_libraries(pagewren-cuttlefish PRIVATE er_core er_engine Cutefish::Toolkit)
target_compile_options(pagewren-cuttlefish PRIVATE -Wall -Wextra)
