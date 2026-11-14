cmake_minimum_required(VERSION 3.16)
project(allocator_tail_latency C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS ON)   # we need _GNU_SOURCE-level interfaces (sched_setaffinity, RTLD_NEXT)

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

# -O2 rather than -O3: we are measuring the allocator, not the harness, and -O2 is
# what a realistic application is built with. -fno-omit-frame-pointer keeps the
# harness profileable without changing the measured path.
set(CMAKE_C_FLAGS_RELEASE "-O2 -g -fno-omit-frame-pointer")
set(CMAKE_C_FLAGS_DEBUG   "-O0 -g3")

add_compile_options(-Wall -Wextra -Wshadow -Wconversion -Wsign-conversion -Wvla)

option(ATL_SANITIZE "Build the harness and tests with ASan/UBSan" OFF)
if(ATL_SANITIZE)
  add_compile_options(-fsanitize=address,undefined -fno-sanitize-recover=all)
  add_link_options(-fsanitize=address,undefined)
endif()

find_package(Threads REQUIRED)

# ---------------------------------------------------------------- core library
add_library(atl_core STATIC
  harness/src/rng.c
  harness/src/clock.c
  harness/src/hdrhist.c
  harness/src/jsonw.c
  harness/src/sizedist.c
  harness/src/procstat.c
  harness/src/cgroup.c
  harness/src/outliers.c
  harness/src/workload.c
)
target_include_directories(atl_core PUBLIC harness/include)
target_link_libraries(atl_core PUBLIC Threads::Threads m)

# ---------------------------------------------------------------------- tests
include(CTest)
enable_testing()

set(ATL_TESTS
  test_rng
  test_clock
  test_hdrhist
  test_jsonw
  test_sizedist
  test_procstat
  test_cgroup
  test_outliers
  test_workload
)

foreach(t IN LISTS ATL_TESTS)
  add_executable(${t} tests/${t}.c)
  target_link_libraries(${t} PRIVATE atl_core)
  target_include_directories(${t} PRIVATE tests)
  add_test(NAME ${t} COMMAND ${t})
  set_tests_properties(${t} PROPERTIES TIMEOUT 300)
endforeach()
