add_executable(bench_books bench_books.cpp)
target_link_libraries(bench_books PRIVATE itch_core)

# Bake the exact compiler flags into the binary so every results file records
# how the measured code was built. A generated header (rather than -D on the
# command line) because the flag string contains spaces and commas.
string(TOUPPER "${CMAKE_BUILD_TYPE}" build_type_upper)
set(ITCH_BUILD_FLAGS "${CMAKE_CXX_FLAGS} ${CMAKE_CXX_FLAGS_${build_type_upper}} (CMAKE_BUILD_TYPE=${CMAKE_BUILD_TYPE})")
configure_file(build_flags.h.in ${CMAKE_CURRENT_BINARY_DIR}/build_flags.h @ONLY)
target_include_directories(bench_books PRIVATE ${CMAKE_CURRENT_BINARY_DIR})

# Minimal replay driver for perf stat / perf record (see scripts/profile.sh).
add_executable(profile_book profile_book.cpp)
target_link_libraries(profile_book PRIVATE itch_core)
