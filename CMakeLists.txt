cmake_minimum_required(VERSION 3.16)
project(itch_feed_handler LANGUAGES CXX)

# ---- Language standard -------------------------------------------------------
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)          # -std=c++17, not -std=gnu++17
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)  # compile_commands.json for editors/clangd

# Default to Release when no build type is given.
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

# ---- Build-type flags --------------------------------------------------------
# Release: optimise for this CPU. Debug: catch memory errors and undefined behaviour.
set(CMAKE_CXX_FLAGS_RELEASE "-O2 -march=native -DNDEBUG")
set(CMAKE_CXX_FLAGS_DEBUG   "-O0 -g -fsanitize=address,undefined -fno-omit-frame-pointer")
# Sanitizers need their runtime libraries at link time too.
set(CMAKE_EXE_LINKER_FLAGS_DEBUG "-fsanitize=address,undefined")

# ---- Warnings (applied to our targets only, not to GoogleTest) ---------------
add_library(itch_warnings INTERFACE)
target_compile_options(itch_warnings INTERFACE -Wall -Wextra -Wpedantic -Wshadow)

# ---- Core library ------------------------------------------------------------
# Everything except the two main() files. Executables and tests link against it.
add_library(itch_core STATIC
  src/fast_book.cpp
  src/mapped_file.cpp
  src/parser.cpp
  src/reference_book.cpp
  src/udp.cpp
)
target_include_directories(itch_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(itch_core PUBLIC itch_warnings)

# ---- Executables -------------------------------------------------------------
add_executable(itch_replayer src/replayer_main.cpp)
target_link_libraries(itch_replayer PRIVATE itch_core)

add_executable(itch_feed_handler src/feed_handler_main.cpp)
target_link_libraries(itch_feed_handler PRIVATE itch_core)

add_executable(itch_stats src/itch_stats_main.cpp)
target_link_libraries(itch_stats PRIVATE itch_core)

add_executable(itch_book src/itch_book_main.cpp)
target_link_libraries(itch_book PRIVATE itch_core)

add_executable(itch_diff src/itch_diff_main.cpp)
target_link_libraries(itch_diff PRIVATE itch_core)

# ---- Benchmarks (meaningful only in Release) ----------------------------------
add_subdirectory(bench)

# ---- Tests -------------------------------------------------------------------
option(ITCH_BUILD_TESTS "Build unit tests" ON)
if(ITCH_BUILD_TESTS)
  enable_testing()
  add_subdirectory(tests)
endif()
