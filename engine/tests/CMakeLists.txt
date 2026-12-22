# The tests run Values blocks on purpose (deprecated, removed at 1.0, #258): no deprecation warning for them.
add_compile_definitions(PAPERBOAT_ALLOW_VALUES_BLOCKS)

# The run core's tests (#255): the test files that need only paperboat::run (the run, its blocks, the solvers),
# with no host, process, socket or thread. Natively they are a ctest each; a WebAssembly build (PAPERBOAT_CORE_ONLY
# with PAPERBOAT_BUILD_TESTS, CMakePresets.json's "wasm-tests") runs the same binary under Wasmtime
# (CMAKE_CROSSCOMPILING_EMULATOR), the test data mapped in at its own path.
if(NOT WIN32)  # Windows builds its own few below
add_executable(paperboat_core_tests
  solve_test.cpp
  interactive_test.cpp
  step_test.cpp
  station_test.cpp
  moved_blocks_test.cpp
  events_test.cpp
  variables_test.cpp
  connection_test.cpp
  toolkit_phase1_test.cpp
  math_signal_test.cpp
  matrix_test.cpp
  vector_test.cpp
  run_steps_test.cpp
  model_outputs_test.cpp
  list_test.cpp
  nan_test.cpp
  sample_test.cpp
  system_test.cpp
  run_data_test.cpp
  series_shared_test.cpp
  outputs_shape_test.cpp
  numeric_block_test.cpp
  numeric_model_test.cpp
)
target_link_libraries(paperboat_core_tests PRIVATE paperboat::run Catch2::Catch2WithMain paperboat_warnings)
target_compile_definitions(paperboat_core_tests PRIVATE PAPERBOAT_TEST_DATA="${CMAKE_CURRENT_SOURCE_DIR}/data")
if(CMAKE_SYSTEM_NAME STREQUAL "WASI")  # Catch2's main(argc, argv) is __main_argc_argv there, in an archive nothing pulls
  target_link_options(paperboat_core_tests PRIVATE -Wl,--undefined=__main_argc_argv)
endif()
# The toolkit plugin ABI's module side (simplicial#412), with the test toolkit as its plugin; here and as WebAssembly.
# The module side is compiled in with its imports as function pointers (PB_PLUGIN_TEST_HOST), so the test is their host.
add_executable(paperboat_plugin_module_tests plugin_module_test.cpp plugins/abi.cpp ../toolkit/src/plugin_module.cpp)
target_compile_definitions(paperboat_plugin_module_tests PRIVATE PB_PLUGIN_TEST_HOST=1)
target_link_libraries(paperboat_plugin_module_tests PRIVATE paperboat::toolkit Catch2::Catch2WithMain paperboat_warnings)
if(CMAKE_SYSTEM_NAME STREQUAL "WASI")
  target_link_options(paperboat_plugin_module_tests PRIVATE -Wl,--undefined=__main_argc_argv)
  # the test toolkit as a plugin module, abitest.plugin.wasm: Wasmtime instantiates it (its paperboat_plugin imports
  # trap, unused here) and calls its ABI's version and its catalog, which answer 1 and PB_PLUGIN_OK
  paperboat_add_toolkit_plugin(paperboat_abitest_plugin NAME abitest SOURCES plugins/abi.cpp)
  list(GET CMAKE_CROSSCOMPILING_EMULATOR 0 _pb_wasmtime)
  foreach(_call abi:1 catalog:0)
    string(REPLACE ":" ";" _call "${_call}")
    list(GET _call 0 _fn)
    list(GET _call 1 _answer)
    add_test(NAME abitest_plugin_wasm_${_fn}
             COMMAND "${_pb_wasmtime}" run -W exceptions=y -W unknown-imports-trap=y --invoke pb_plugin_${_fn}
                     $<TARGET_FILE:paperboat_abitest_plugin>)
    set_tests_properties(abitest_plugin_wasm_${_fn} PROPERTIES PASS_REGULAR_EXPRESSION "(^|\n)${_answer}\n")  # after Wasmtime's --invoke warning
  endforeach()
endif()
if(PAPERBOAT_CORE_ONLY)
  add_test(NAME paperboat_plugin_module_tests COMMAND paperboat_plugin_module_tests --reporter compact)
  # One ctest for the whole binary: discovering the cases would run the emulator at build time. The compact
  # reporter names a failed case on one line, readable in CI's log at a glance.
  add_test(NAME paperboat_core_tests COMMAND paperboat_core_tests --reporter compact)
  return()
endif()
include(Catch)
catch_discover_tests(paperboat_core_tests)
catch_discover_tests(paperboat_plugin_module_tests)
endif()

# An install tree carries no optional toolkit (pb#297): the release guard, runnable with ctest.
# scripts/check_bundle.py reads TOML with tomllib, which Python has from 3.11 (a Mac's python3 can be 3.9): look for one
# that is new enough, and say so when none is there.
if(NOT PAPERBOAT_TEST_PYTHON)
  find_package(Python3 3.11 QUIET COMPONENTS Interpreter)
  if(Python3_FOUND)
    set(PAPERBOAT_TEST_PYTHON "${Python3_EXECUTABLE}")
  endif()
endif()
if(PAPERBOAT_TEST_PYTHON)
  add_test(NAME bundle_no_optional_toolkits
    COMMAND ${CMAKE_COMMAND}
      -DBUILD_DIR=${CMAKE_BINARY_DIR}
      -DROOT=${CMAKE_CURRENT_SOURCE_DIR}/../..
      -DPYTHON=${PAPERBOAT_TEST_PYTHON}
      -DCONFIG=$<CONFIG>
      -P ${CMAKE_CURRENT_SOURCE_DIR}/bundle_test.cmake)
  set_tests_properties(bundle_no_optional_toolkits PROPERTIES LABELS bundle)
else()
  message(STATUS "no Python 3.11 or newer (tomllib): the install-tree bundle check is off")
endif()

# The run core reaches no host header (#255): paperboat_run's, paperboat_toolkit's and paperboat_solvers' sources
# and the run's headers.
file(GLOB core_boundary_files "${CMAKE_CURRENT_SOURCE_DIR}/../toolkit/include/paperboat/toolkit/*.hpp")
list(FILTER core_boundary_files EXCLUDE REGEX "/(installer|platform|self|update|plugin)\\.hpp$")
# Keep in step with paperboat_run's headers and scripts/nan_lint.py's CORE_RUN_HEADERS.
foreach(header IN ITEMS run graph executor station cache sample system)
  list(APPEND core_boundary_files "${CMAKE_CURRENT_SOURCE_DIR}/../core/include/paperboat/core/${header}.hpp")
endforeach()
list(APPEND core_boundary_files "${CMAKE_CURRENT_SOURCE_DIR}/../core/include/paperboat/system.h")  # the station ABI
list(APPEND core_boundary_files "${CMAKE_CURRENT_SOURCE_DIR}/../core/src/station_module.cpp")  # a module's entry (WASI only)
foreach(target IN ITEMS paperboat_run paperboat_toolkit paperboat_solvers)
  get_target_property(target_sources ${target} SOURCES)
  get_target_property(target_dir ${target} SOURCE_DIR)
  foreach(source IN LISTS target_sources)
    cmake_path(ABSOLUTE_PATH source BASE_DIRECTORY "${target_dir}")
    list(APPEND core_boundary_files "${source}")
  endforeach()
endforeach()
list(JOIN core_boundary_files "|" core_boundary_files)
add_test(NAME run_core_reaches_no_host
  COMMAND ${CMAKE_COMMAND} "-DFILES=${core_boundary_files}" -P ${CMAKE_CURRENT_SOURCE_DIR}/core_boundary_test.cmake)

# The release tarball's folder (scripts/pack.sh) opens a flow on its scratchpad (#92).
if(UNIX)
  # scripts/build_wasm.sh with an absolute BUILD_DIR, and a relative one (#305): a stand-in cmake, nothing built
  add_test(NAME build_wasm_takes_any_build_dir COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/build_wasm_dir_test.sh)
  add_test(NAME release_opens_on_scratchpad COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/release_test.sh ${CMAKE_BINARY_DIR})
endif()

# Windows builds only the process-layer and solver tests; the rest of the suite uses POSIX (setenv, sh, /tmp).
if(WIN32)
  add_executable(paperboat_process_tests process_test.cpp)
  target_link_libraries(paperboat_process_tests PRIVATE paperboat::core Catch2::Catch2WithMain paperboat_warnings)
  add_executable(paperboat_solve_tests solve_test.cpp)  # MSVC with SUNDIALS' cvode and ida too
  target_link_libraries(paperboat_solve_tests PRIVATE paperboat::toolkit Catch2::Catch2WithMain paperboat_warnings)
  include(Catch)
  catch_discover_tests(paperboat_process_tests)
  catch_discover_tests(paperboat_solve_tests)
  return()
endif()

add_executable(paperboat_tests
  sandbox_guard.cpp
  descriptor_test.cpp
  toolkit_install_test.cpp
  core_test.cpp
  analysis_test.cpp
  page_test.cpp
  record_test.cpp
  results_test.cpp
  cache_test.cpp
  speed_test.cpp
  flow_type_test.cpp
  cli_test.cpp
  update_test.cpp
  self_test.cpp
  process_test.cpp
  hubs_test.cpp
  workspace_test.cpp
  examples_test.cpp
  remote_test.cpp
  server_test.cpp
  local_only_test.cpp
  shared_guest_test.cpp
  subsystems_test.cpp
)
target_link_libraries(paperboat_tests
  PRIVATE paperboat::toolkit paperboat::core paperboat::pbr nlohmann_json::nlohmann_json tomlplusplus::tomlplusplus
          Catch2::Catch2WithMain paperboat_warnings)
# server_test's sockets: ixwebsocket's headers only, its code is core's (linking it again doubled its globals)
target_include_directories(paperboat_tests PRIVATE $<TARGET_PROPERTY:ixwebsocket,INTERFACE_INCLUDE_DIRECTORIES>)
# The scratchpad is a standalone-engine target (engine/CMakeLists.txt); test it where it exists.
if(TARGET paperboat_scratchpad)
  target_sources(paperboat_tests PRIVATE scratchpad_test.cpp)
  target_link_libraries(paperboat_tests PRIVATE paperboat_scratchpad)
endif()
if(TARGET paperboat_toolkit_optimization)
  target_sources(paperboat_tests PRIVATE optimization_test.cpp)
  target_link_libraries(paperboat_tests PRIVATE paperboat::toolkit_optimization)
  target_compile_definitions(paperboat_tests PRIVATE PAPERBOAT_HAS_OPTIMIZATION)
endif()
if(TARGET paperboat_toolkit_opencv)
  target_sources(paperboat_tests PRIVATE opencv_test.cpp)
  target_link_libraries(paperboat_tests PRIVATE paperboat::toolkit_opencv)
  target_compile_definitions(paperboat_tests PRIVATE PAPERBOAT_HAS_OPENCV)
endif()
target_compile_definitions(paperboat_tests
  PRIVATE PAPERBOAT_TEST_DATA="${CMAKE_CURRENT_SOURCE_DIR}/data" PAPERBOAT_BENCH_RESULTS="${CMAKE_CURRENT_SOURCE_DIR}/../bench/results"
          SIMPLICIAL_SANDBOX="${CMAKE_CURRENT_SOURCE_DIR}/../../scripts/sandbox.sh")
# The e2e tests' solver station (web/e2e): a spring Model on a Scope, the rig's.
add_executable(paperboat_solver_station solver-station/main.cpp)
target_link_libraries(paperboat_solver_station PRIVATE paperboat::toolkit paperboat::core paperboat_warnings)
target_include_directories(paperboat_solver_station PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_definitions(paperboat_solver_station
  PRIVATE PAPERBOAT_DESCRIPTOR="${CMAKE_CURRENT_SOURCE_DIR}/solver-station/descriptor.toml" PAPERBOAT_TEST_DATA="${CMAKE_CURRENT_SOURCE_DIR}/data")
# The station module's test station (#256), here as the native program its source also is: its starter runs headless.
# Its C file is C, not C++ (#346): the module compiles it as C, and so does this.
enable_language(C)
add_executable(paperboat_module_station
  module-station/main.cpp
  module-station/domain/probe.cpp
  module-station/domain/tank.cpp
  module-station/domain/feedthrough.c
)
target_link_libraries(paperboat_module_station PRIVATE paperboat::core paperboat_warnings)
target_include_directories(paperboat_module_station PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/module-station)
target_compile_definitions(paperboat_module_station PRIVATE PAPERBOAT_DESCRIPTOR="${CMAKE_CURRENT_SOURCE_DIR}/module-station/descriptor.toml")
add_test(NAME module_station_runs_natively COMMAND paperboat_module_station --run)
# A station whose object prints to stdout while it runs, as an FMU's runtime does (#254).
add_executable(paperboat_chatty_station chatty-station/main.cpp)
target_link_libraries(paperboat_chatty_station PRIVATE paperboat::toolkit paperboat::core paperboat_warnings)
add_dependencies(paperboat_tests paperboat_chatty_station)
target_compile_definitions(paperboat_tests PRIVATE PAPERBOAT_TEST_CHATTY_STATION="$<TARGET_FILE:paperboat_chatty_station>")
# The desktop package-replacement e2e's station (web/e2e/desktopPackageReplacement.test.ts): x' = u - k x, run as the station
# host of a .pst (--module, --descriptor, --port), so the e2e starts a package through the real `start` with a station built here.
add_executable(paperboat_replacement_station replacement-station/main.cpp)
target_link_libraries(paperboat_replacement_station PRIVATE paperboat::toolkit paperboat::core paperboat_warnings)
target_compile_definitions(paperboat_replacement_station
  PRIVATE PAPERBOAT_DESCRIPTOR="${CMAKE_CURRENT_SOURCE_DIR}/replacement-station/descriptor.toml")
# Toolkit plugins (pb#352): two tiny ones, one built for another paperboat.
if(PAPERBOAT_SHARED_LIBS)
  foreach(plugin good bad)
    set(plugin_name plugintest)
    if(plugin STREQUAL "bad")
      set(plugin_name badabi)
    endif()
    add_library(paperboat_plugin_${plugin_name} SHARED plugins/${plugin}.cpp)
    target_link_libraries(paperboat_plugin_${plugin_name} PRIVATE paperboat::toolkit)
    set_target_properties(paperboat_plugin_${plugin_name} PROPERTIES
      LIBRARY_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/plugins/${plugin}"
      RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/plugins/${plugin}")
    add_dependencies(paperboat_tests paperboat_plugin_${plugin_name})
  endforeach()
  # the scratchpad e2e's installed toolkit (web/e2e/solver.test.ts: PAPERBOAT_TOOLKIT_PATH), kept out of plugins/ (plugin_test counts those)
  add_library(paperboat_plugin_continuoustest SHARED plugins/continuous.cpp)
  target_link_libraries(paperboat_plugin_continuoustest PRIVATE paperboat::toolkit)
  set_target_properties(paperboat_plugin_continuoustest PROPERTIES
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/e2e-toolkits/continuoustest"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/e2e-toolkits/continuoustest")
  add_dependencies(paperboat_tests paperboat_plugin_continuoustest)
  target_sources(paperboat_tests PRIVATE plugin_test.cpp)
  target_compile_definitions(paperboat_tests PRIVATE PAPERBOAT_TEST_PLUGINS="${CMAKE_CURRENT_BINARY_DIR}/plugins")
endif()
# `paperboat new` (tools/new_station.cpp): only when the tools are built.
if(TARGET simplicial_new)
  target_sources(paperboat_tests PRIVATE new_test.cpp)
  target_link_libraries(paperboat_tests PRIVATE simplicial_new)
endif()
if(TARGET simplicial-engine)
  target_compile_definitions(paperboat_tests PRIVATE PAPERBOAT_TEST_CLI="$<TARGET_FILE:simplicial-engine>")
endif()

# the signal test's own process: signals sent across the start of the paperboat it asks (paperboat#256)
add_executable(toolkit_signal_probe toolkit_signal_probe.cpp)
target_link_libraries(toolkit_signal_probe PRIVATE paperboat::toolkit_host paperboat_warnings)
target_compile_definitions(paperboat_tests PRIVATE PAPERBOAT_TEST_SIGNAL_PROBE="$<TARGET_FILE:toolkit_signal_probe>")
add_dependencies(paperboat_tests toolkit_signal_probe)

include(Catch)
catch_discover_tests(paperboat_tests)

# WebAssembly toolkit plugins loaded and run by the engine (simplicial#412): the test toolkit as abitest.plugin.wasm
# (the WebAssembly build's, in PAPERBOAT_TEST_WASM_PLUGINS), against the same toolkit compiled in natively under another
# name. Its cases skip without Wasmtime (PAPERBOAT_WASMTIME) or without the module (scripts/test_wasm_plugins.sh has both).
set(PAPERBOAT_TEST_WASM_PLUGINS "" CACHE PATH "A folder with abitest.plugin.wasm, for paperboat_wasm_plugin_tests")
add_executable(paperboat_wasm_plugin_tests wasm_plugin_test.cpp plugins/abi_native.cpp)
target_compile_definitions(paperboat_wasm_plugin_tests PRIVATE PAPERBOAT_TEST_WASM_PLUGINS="${PAPERBOAT_TEST_WASM_PLUGINS}")
target_link_libraries(paperboat_wasm_plugin_tests PRIVATE paperboat::core tomlplusplus::tomlplusplus Catch2::Catch2WithMain paperboat_warnings)
if(PAPERBOAT_WASMTIME)  # the hostile modules' cases build their WAT with Wasmtime's wat2wasm
  target_compile_definitions(paperboat_wasm_plugin_tests PRIVATE PAPERBOAT_HAS_WASMTIME)
  target_include_directories(paperboat_wasm_plugin_tests SYSTEM PRIVATE "${PAPERBOAT_WASMTIME}/include")
endif()
catch_discover_tests(paperboat_wasm_plugin_tests)

# The installed SDK's version rule: a 0.1 station configures against a newer 0.x SDK (sdk_version_test.cmake).
file(STRINGS "${CMAKE_CURRENT_SOURCE_DIR}/../CMakeLists.txt" _pb_version_rule REGEX "PaperboatConfigVersion.cmake COMPATIBILITY")
string(REGEX REPLACE ".*COMPATIBILITY ([A-Za-z]+).*" "\\1" _pb_version_rule "${_pb_version_rule}")
add_test(NAME sdk_version_accepts_older_0x
  COMMAND ${CMAKE_COMMAND} "-DCOMPATIBILITY=${_pb_version_rule}" "-DOUT=${CMAKE_CURRENT_BINARY_DIR}/sdk-version-test"
          -P ${CMAKE_CURRENT_SOURCE_DIR}/sdk_version_test.cmake)

# The Values deprecation reaches a station built against the installed SDK (#329): its warning is at the station's line.
add_test(NAME sdk_station_values_deprecation
  COMMAND ${CMAKE_COMMAND} -DBUILD_DIR=${CMAKE_BINARY_DIR} -DSOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR}/deprecation-station
          -DCXX=${CMAKE_CXX_COMPILER} "-DGENERATOR=${CMAKE_GENERATOR}" -DMAKE_PROGRAM=${CMAKE_MAKE_PROGRAM} -DCONFIG=$<CONFIG>
          -P ${CMAKE_CURRENT_SOURCE_DIR}/sdk_deprecation_test.cmake)
