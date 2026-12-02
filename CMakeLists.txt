cmake_minimum_required(VERSION 3.20)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "build type")
endif()
project(pagewren VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# crengine (static, EPUB only). Its CMake expects to be the top-level project,
# so point its module path at its own cmake/ directory first.
list(APPEND CMAKE_MODULE_PATH ${CMAKE_CURRENT_SOURCE_DIR}/third_party/crengine/cmake)
set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
set(ANTIWORD off CACHE STRING "" FORCE)
set(CHMLIB off CACHE STRING "" FORCE)
add_subdirectory(third_party/crengine EXCLUDE_FROM_ALL)
# crengine generates crsetup.h into its build dir but only exposes it PRIVATE.
target_include_directories(crengine PUBLIC ${CMAKE_CURRENT_BINARY_DIR}/third_party/crengine)

enable_testing()
add_subdirectory(src/core)
add_subdirectory(src/engine)
add_subdirectory(src/ui)
add_subdirectory(src/tools)
