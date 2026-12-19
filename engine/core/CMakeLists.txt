# engine/core: the generic station. Checks a station and a graph against a catalog, runs
# them, and serves the protocol over WebSocket (and a web station over HTTP, same port). A domain station links it and
# provides only its descriptor, starters and own templates (GUIDELINES §6).

# paperboat_run, the run core (#255): the station, the graph compiler, the cache, the run loop and its
# executors, analyses. It builds for wasm32-wasip1 as well as natively, so it never touches a socket, a
# process or a plugin; it reports through Emit. Everything else here is the native host, paperboat_core.
add_library(paperboat_run ${PAPERBOAT_LIB_TYPE}
  src/station.cpp
  src/graph.cpp
  src/cache.cpp
  src/run.cpp
  src/executors.cpp
  src/analysis.cpp
  src/sample.cpp
  src/system.cpp
  src/flow_file.cpp
  src/page.cpp
)
add_library(paperboat::run ALIAS paperboat_run)
target_include_directories(paperboat_run PUBLIC $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include> $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>)
set_target_properties(paperboat_run PROPERTIES EXPORT_NAME run)
target_link_libraries(paperboat_run
  PUBLIC paperboat::toolkit nlohmann_json::nlohmann_json
  PRIVATE paperboat_warnings)
if(CMAKE_SYSTEM_NAME STREQUAL "WASI")
  # A station module's entry (#256): its station's main() run once for the station ABI (StationModule.cmake).
  add_library(paperboat_station_entry OBJECT src/station_module.cpp)
  add_library(paperboat::station_entry ALIAS paperboat_station_entry)
  set_target_properties(paperboat_station_entry PROPERTIES EXPORT_NAME station_entry)
  target_link_libraries(paperboat_station_entry PRIVATE paperboat_run paperboat_warnings)
endif()
if(PAPERBOAT_CORE_ONLY)
  return()
endif()

# The web station bridge (web/station.js), embedded so every station serves it.
file(READ web/station.js PAPERBOAT_STATION_JS)
configure_file(src/station_js.cpp.in ${CMAKE_CURRENT_BINARY_DIR}/station_js.cpp @ONLY)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS web/station.js)

# The process layer is per platform: fork/poll on POSIX, CreateProcess and job objects on Windows.
if(WIN32)
  set(PAPERBOAT_PROCESS_SOURCE src/process_win.cpp)
else()
  set(PAPERBOAT_PROCESS_SOURCE src/process.cpp)
endif()

add_library(paperboat_core ${PAPERBOAT_LIB_TYPE}
  src/session.cpp
  src/serve.cpp
  src/web/http.cpp
  src/web/page_server.cpp
  src/web/page_state.cpp
  src/web/hub_routes.cpp
  src/web/live_flow.cpp
  src/web/package_routes.cpp
  src/web/station_routes.cpp
  src/web/workspace_routes.cpp
  src/web/write_failure.cpp
  src/hubs.cpp
  src/workspace.cpp
  src/examples.cpp
  src/subsystems.cpp
  src/record.cpp
  src/results_sink.cpp
  src/main.cpp
  ${PAPERBOAT_PROCESS_SOURCE}
  src/station_manager/ports.cpp
  src/station_manager/records.cpp
  src/station_manager/builds.cpp
  src/station_manager/environments.cpp
  src/station_manager/lifecycle.cpp
  src/station_manager/web_app.cpp
  src/station_manager/check.cpp
  src/station_manager/package.cpp
  src/remote.cpp
  ${CMAKE_CURRENT_BINARY_DIR}/station_js.cpp
)
add_library(paperboat::core ALIAS paperboat_core)

target_include_directories(paperboat_core PUBLIC $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include> $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>)
# A run record says which paperboat wrote it (#277); the tools use the same project version.
target_compile_definitions(paperboat_core PRIVATE PAPERBOAT_VERSION="${PAPERBOAT_VERSION}")
set_target_properties(paperboat_core PROPERTIES EXPORT_NAME core)
target_link_libraries(paperboat_core
  PUBLIC paperboat::run paperboat::toolkit_host nlohmann_json::nlohmann_json
  PRIVATE ixwebsocket $<BUILD_INTERFACE:tomlplusplus::tomlplusplus> paperboat_pbr paperboat_warnings)
if(WIN32)
  target_link_libraries(paperboat_core PRIVATE ws2_32 iphlpapi)  # port checks in station_manager
endif()

