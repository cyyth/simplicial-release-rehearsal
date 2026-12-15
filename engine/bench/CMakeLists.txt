# paperboat_bench (#258, E1): the engine's benchmark fixtures (README.md), run through the run core alone, so the
# same program builds natively and for WebAssembly (CMakePresets.json's "wasm-tests"). scripts/bench.sh times both.
add_executable(paperboat_bench
  bench.cpp
  stations/MotorMSD/domain/motor_msd.cpp
  stations/MotorMSDLumped/domain/motor_msd_lumped.cpp
  stations/MotorMSDPID/domain/motor_msdpid.cpp
  stations/Parity/domain/parity.cpp
  numbers/motor_msd_lumped.cpp
  numbers/motor_msdpid.cpp)
target_include_directories(paperboat_bench PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(paperboat_bench PRIVATE paperboat::run paperboat_warnings)
# QA's stations are Articula's output as it is today, Values Models: measured as they are, without the deprecation
# warning (#258) a regenerated fixture won't need.
target_compile_definitions(paperboat_bench PRIVATE PAPERBOAT_ALLOW_VALUES_BLOCKS)
# MotorMSD is Articula's output of 2026-12-07 as it is: its Newton's message helper shadows a parameter, which the
# generator has since dropped
if(NOT MSVC)
  set_source_files_properties(stations/MotorMSD/domain/motor_msd.cpp PROPERTIES COMPILE_OPTIONS -Wno-shadow)
endif()
# Clang's -Wconversion also checks signedness and a double taken as a bool, which GCC's doesn't: the generated fixtures
# index with int and test a Real parameter as a condition (#369)
set_property(SOURCE stations/MotorMSD/domain/motor_msd.cpp APPEND PROPERTY COMPILE_OPTIONS
  $<$<CXX_COMPILER_ID:Clang,AppleClang>:-Wno-sign-conversion>)
set_property(SOURCE stations/MotorMSDPID/domain/motor_msdpid.cpp APPEND PROPERTY COMPILE_OPTIONS
  $<$<CXX_COMPILER_ID:Clang,AppleClang>:-Wno-float-conversion>)

# The fixtures' results, bit for bit: a change that should leave the numbers alone (the fast path, E1) keeps
# identity.txt's digests; one that changes them on purpose rewrites them (paperboat_bench <dir> --write <file>) and
# says why. They are WebAssembly's, the same bits on every platform, so the test is the wasm-tests build's. Native bits
# depend on the compiler and the C library (one Linux x86_64 machine's differ from CI's) until W4 (#257): there a
# change is checked against the digests of the build before it, by hand (README.md).
if(PAPERBOAT_BUILD_TESTS AND CMAKE_SYSTEM_NAME STREQUAL "WASI")
  add_test(NAME bench_identity
    COMMAND paperboat_bench ${CMAKE_CURRENT_SOURCE_DIR} --check ${CMAKE_CURRENT_SOURCE_DIR}/identity.txt)
endif()
