include(FetchContent)

# Download GoogleTest at configure time (pinned version, no system install needed).
FetchContent_Declare(
  googletest
  URL https://github.com/google/googletest/archive/refs/tags/v1.15.2.tar.gz
  DOWNLOAD_EXTRACT_TIMESTAMP TRUE
)
set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(googletest)

include(GoogleTest)

# One test executable for the whole project. Add each new tests/test_<module>.cpp here.
add_executable(unit_tests
  test_books.cpp
  test_endian.cpp
  test_fast_book.cpp
  test_feed.cpp
  test_latency_histogram.cpp
  test_mapped_file.cpp
  test_parser.cpp
)
target_link_libraries(unit_tests PRIVATE itch_core GTest::gtest_main)

# Registers every TEST() with ctest individually.
gtest_discover_tests(unit_tests)
