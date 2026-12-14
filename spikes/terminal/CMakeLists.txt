# E07 terminal prototypes. Disposable; not part of the Licode build.
#
#   cmake -S spikes/terminal -B spikes/terminal/build -G Ninja
#   cmake --build spikes/terminal/build
#
# FTXUI is fetched at configure time from GitHub, pinned to v7.0.3.
cmake_minimum_required(VERSION 3.24)
project(licode_e07 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)

find_package(Qt6 REQUIRED COMPONENTS Core)

include(FetchContent)
set(FTXUI_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(FTXUI_BUILD_DOCS OFF CACHE BOOL "" FORCE)
set(FTXUI_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(FTXUI_ENABLE_INSTALL OFF CACHE BOOL "" FORCE)
FetchContent_Declare(ftxui
  GIT_REPOSITORY https://github.com/ArthurSonzogni/FTXUI.git
  GIT_TAG f921fad208912747c17d129a8ef75ec7624b6eec # v7.0.3
  GIT_SHALLOW FALSE)
FetchContent_MakeAvailable(ftxui)

add_library(e07_replay STATIC replay.cpp replay.h)
target_link_libraries(e07_replay PUBLIC Qt6::Core)

add_executable(e07-line line_proto.cpp)
target_link_libraries(e07-line PRIVATE e07_replay)

add_executable(e07-ftxui ftxui_proto.cpp)
target_link_libraries(e07-ftxui PRIVATE e07_replay ftxui::component ftxui::dom ftxui::screen)
