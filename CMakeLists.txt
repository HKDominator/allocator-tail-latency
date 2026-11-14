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
  harness/src/preload_probe.c
  harness/src/precondition.c
  harness/src/allocid.c
  harness/src/runrecord.c
)
target_include_directories(atl_core PUBLIC harness/include)
target_link_libraries(atl_core PUBLIC Threads::Threads m)

# ------------------------------------------------------------------- harness
#
# One process runs one configuration and emits one run record. Allocator state
# carries over within a process -- retained spans, grown arenas, warm thread
# caches -- so running two cells in one process would let the first contaminate
# the second.
add_executable(atl_harness harness/src/main.c)
target_link_libraries(atl_harness PRIVATE atl_core dl)
set_target_properties(atl_harness PROPERTIES OUTPUT_NAME atl-harness)
# The interposer's symbols are weak undefined references here; they have to stay
# in the dynamic symbol table so LD_PRELOAD can satisfy them at run time.
target_link_options(atl_harness PRIVATE -rdynamic)

# ------------------------------------------------------- page-return interposer
#
# Built as a shared library and injected with LD_PRELOAD. It counts the
# syscalls an allocator uses to give pages back, which no procfs counter
# reports. Deliberately does not interpose malloc: the allocator under test is
# itself selected by preloading, and a second layer in front of it would sit on
# the hot path being measured.
add_library(atl_preload SHARED harness/preload/atl_preload.c)
target_include_directories(atl_preload PRIVATE harness/include)
target_link_libraries(atl_preload PRIVATE dl)
set_target_properties(atl_preload PROPERTIES
  C_VISIBILITY_PRESET default
  POSITION_INDEPENDENT_CODE ON)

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
  test_precondition
  test_allocid
)

foreach(t IN LISTS ATL_TESTS)
  add_executable(${t} tests/${t}.c)
  target_link_libraries(${t} PRIVATE atl_core dl)
  target_include_directories(${t} PRIVATE tests)
  add_test(NAME ${t} COMMAND ${t})
  set_tests_properties(${t} PROPERTIES TIMEOUT 300)
endforeach()

# The interposer test runs the same binary twice, because both outcomes have to
# hold: preloaded, the counters must move by exactly the right amount; not
# preloaded, the harness must report attribution as unavailable rather than
# reporting zeroes that read as "the allocator released nothing".
add_executable(test_preload tests/test_preload.c)
target_link_libraries(test_preload PRIVATE atl_core dl)
target_include_directories(test_preload PRIVATE tests)
# The weak symbols must stay undefined-but-resolvable at run time, which needs
# the dynamic symbol table to carry them.
target_link_options(test_preload PRIVATE -rdynamic)

add_test(NAME test_preload_absent COMMAND test_preload absent)
add_test(NAME test_preload_present COMMAND test_preload present)
set_tests_properties(test_preload_present PROPERTIES
  ENVIRONMENT "LD_PRELOAD=$<TARGET_FILE:atl_preload>")
set_tests_properties(test_preload_absent test_preload_present
  PROPERTIES TIMEOUT 120)
