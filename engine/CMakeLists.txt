cmake_minimum_required(VERSION 3.25)
project(paperboat VERSION 0.12.1 LANGUAGES CXX)  # the one version: --version, packages, and the v<version> release tag
set(PAPERBOAT_PRERELEASE "rc.1")  # "" for a stable release; the tag is v<VERSION>[-<PRERELEASE>] (GUIDELINES §9, Versioning)
set(PAPERBOAT_VERSION "${PROJECT_VERSION}")
if(PAPERBOAT_PRERELEASE)
  string(APPEND PAPERBOAT_VERSION "-${PAPERBOAT_PRERELEASE}")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# Off when a station pulls the engine in with add_subdirectory: it only needs the libraries.
option(PAPERBOAT_BUILD_TESTS "Build the Catch2 tests" ${PROJECT_IS_TOP_LEVEL})
option(PAPERBOAT_BUILD_TOOLS "Build paperboat-catalog" ${PROJECT_IS_TOP_LEVEL})
include(GNUInstallDirs)
# The run core alone (#255): paperboat_run, paperboat_toolkit and paperboat_solvers (with SUNDIALS), no host,
# server, tools or scratchpad. What a WebAssembly build makes (wasm32-wasip1, CMakePresets.json's "wasm"), where
# it is the default; a native build can ask for it too.
set(_pb_core_only_default OFF)
if(CMAKE_SYSTEM_NAME STREQUAL "WASI")
  set(_pb_core_only_default ON)
endif()
option(PAPERBOAT_CORE_ONLY "Build only the run core (run, toolkit, solvers): no host, server or tools" ${_pb_core_only_default})
if(CMAKE_SYSTEM_NAME STREQUAL "WASI")
  if(NOT PAPERBOAT_CORE_ONLY)
    message(FATAL_ERROR "A WebAssembly build is the run core only: the host (server, processes, installers) stays native")
  endif()
  # C++ exceptions in the new encoding (exnref); no fused multiply-add contracted by the compiler, so the
  # module's doubles follow the source; no threads and no relaxed SIMD (wasm32-wasip1's defaults).
  set(_pb_wasm_compile $<$<COMPILE_LANGUAGE:CXX>:-fwasm-exceptions> "$<$<COMPILE_LANGUAGE:CXX>:SHELL:-mllvm -wasm-use-legacy-eh=false>"
                       -ffp-contract=off)
  # No absolute path of this machine in a module (__FILE__ in SUNDIALS' error macros, asserts): the engine's
  # sources, the build tree (FetchContent's _deps) and the SDK under fixed names, so a module's bytes, and its
  # sha256 in a .pst, don't depend on where it was built (clang maps the longest prefix that matches).
  set(_pb_wasm_paths "-ffile-prefix-map=${CMAKE_CURRENT_SOURCE_DIR}=/paperboat/engine"
       "-ffile-prefix-map=${CMAKE_BINARY_DIR}=/paperboat/build")
  if(WASI_SDK_PREFIX)
    list(APPEND _pb_wasm_paths "-ffile-prefix-map=${WASI_SDK_PREFIX}=/wasi-sdk")
  endif()
  add_compile_options(${_pb_wasm_compile} ${_pb_wasm_paths})
  add_link_options(-fwasm-exceptions -lunwind)
  # The same for code outside this directory that links the run core: a station module's own (#256). Installed
  # (the WebAssembly SDK, paperboat#300) without this machine's paths: PaperboatConfig.cmake maps the SDK's own.
  add_library(paperboat_wasm_options INTERFACE)
  add_library(paperboat::wasm_options ALIAS paperboat_wasm_options)
  set_target_properties(paperboat_wasm_options PROPERTIES EXPORT_NAME wasm_options)
  target_compile_options(paperboat_wasm_options INTERFACE ${_pb_wasm_compile} "$<BUILD_INTERFACE:${_pb_wasm_paths}>")
  target_link_options(paperboat_wasm_options INTERFACE -fwasm-exceptions -lunwind)
  include(cmake/StationModule.cmake)
elseif(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
  # Native builds too (simplicial-engine, the scratchpad, the native SDK and what links it): no fused multiply-add the
  # compiler contracts on its own (paperboat#301, as the modules), so a native run's doubles follow the source.
  # MSVC doesn't contract under its default /fp:precise.
  add_compile_options(-ffp-contract=off)
endif()
option(PAPERBOAT_STATIC_RUNTIME "Link libstdc++ and libgcc statically, so a release binary needs only glibc" OFF)
# Shared engine libraries (pb#352): one copy of the registry, the solvers' run defaults and the toolkit
# code per process, so a toolkit is a plugin the hosts load at runtime and installs without an engine
# rebuild. On for a standalone build on Linux and macOS; static when a station pulls
# the engine in, and on Windows (its SDK uses the static MSVC runtime, #222).
set(_pb_shared_default OFF)
if(PROJECT_IS_TOP_LEVEL AND NOT WIN32 AND NOT CMAKE_SYSTEM_NAME STREQUAL "WASI")
  set(_pb_shared_default ON)
endif()
option(PAPERBOAT_SHARED_LIBS "Build paperboat_core, paperboat_toolkit and paperboat_solvers as shared libraries" ${_pb_shared_default})
if(PAPERBOAT_SHARED_LIBS AND PAPERBOAT_STATIC_RUNTIME AND NOT MSVC)
  # A plugin and its host must share one C++ runtime: a statically linked libstdc++ in the binary
  # would be a second copy beside the one the shared libraries and plugins use.
  message(STATUS "PAPERBOAT_STATIC_RUNTIME is ignored with PAPERBOAT_SHARED_LIBS: the runtime is shared")
  set(PAPERBOAT_STATIC_RUNTIME OFF)
endif()
if(PAPERBOAT_SHARED_LIBS)
  # An installed binary and plugin find the engine libraries beside it, wherever the prefix is.
  if(APPLE)
    set(CMAKE_INSTALL_RPATH "@loader_path/../${CMAKE_INSTALL_LIBDIR}")
  else()
    set(CMAKE_INSTALL_RPATH "$ORIGIN/../${CMAKE_INSTALL_LIBDIR}")
  endif()
endif()
# The SDK (pb#177): install paperboat::core, paperboat::toolkit and their headers, so a station can
# find_package(Paperboat) instead of building the engine from source.
option(PAPERBOAT_INSTALL "Install the SDK (libraries, headers, CMake config)" ${PROJECT_IS_TOP_LEVEL})

if(PAPERBOAT_INSTALL)
  # The libraries and their dependencies go to the "dev" component (paperboat-dev); bin/ and share/ name "runtime".
  set(CMAKE_INSTALL_DEFAULT_COMPONENT_NAME dev)
  set(JSON_Install ON CACHE BOOL "" FORCE)
endif()

if(MSVC AND PAPERBOAT_STATIC_RUNTIME)  # no vcruntime DLL to install next to the .exe; set before the dependencies are fetched
  set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()

# Dependencies: use an installed copy if there is one, otherwise fetch a pinned release, checked by its SHA256.
include(FetchContent)
# json's release asset comes from GitHub's asset store, which fails now and then (pb#218): three URLs, tried in turn
# (they differ, ?try=N, as a URL that failed once is skipped); DOWNLOAD_NAME keeps the file's .tar.xz
set(PAPERBOAT_JSON_URL https://github.com/nlohmann/json/releases/download/v3.12.0/json.tar.xz)
FetchContent_Declare(nlohmann_json
  URL ${PAPERBOAT_JSON_URL}?try=1 ${PAPERBOAT_JSON_URL}?try=2 ${PAPERBOAT_JSON_URL}?try=3
  DOWNLOAD_NAME json.tar.xz
  URL_HASH SHA256=42f6e95cad6ec532fd372391373363b62a14af6d771056dbfc86160e6dfff7aa
  FIND_PACKAGE_ARGS 3.11)
FetchContent_Declare(tomlplusplus
  URL https://github.com/marzer/tomlplusplus/archive/refs/tags/v3.4.0.tar.gz
  URL_HASH SHA256=8517f65938a4faae9ccf8ebb36631a38c1cadfb5efa85d9a72e15b9e97d25155
  FIND_PACKAGE_ARGS 3.4)
FetchContent_MakeAvailable(nlohmann_json tomlplusplus)

add_library(paperboat_warnings INTERFACE)
add_library(paperboat::warnings ALIAS paperboat_warnings)
set_target_properties(paperboat_warnings PROPERTIES EXPORT_NAME warnings)
if(MSVC)
  target_compile_options(paperboat_warnings INTERFACE /W4 /permissive-)
else()
  target_compile_options(paperboat_warnings INTERFACE -Wall -Wextra -Wpedantic -Wshadow -Wconversion)
endif()
# Our own code builds with no warning (#306): CI's Linux build makes each one an error. Only this build's, never a
# station's that links the SDK. GCC's flow analysis warnings that misfire on the standard library's own code
# (-Wfree-nonheap-object in std::variant's copy, GCC 16) or on a third-party header inlined into ours (pocketfft's
# -Wmaybe-uninitialized) stay warnings.
option(PAPERBOAT_WERROR "Treat warnings in the engine's own code as errors" OFF)
if(PAPERBOAT_WERROR)
  if(MSVC)
    target_compile_options(paperboat_warnings INTERFACE $<BUILD_INTERFACE:/WX>)
  else()
    target_compile_options(paperboat_warnings INTERFACE $<BUILD_INTERFACE:-Werror>
      $<BUILD_INTERFACE:$<$<CXX_COMPILER_ID:GNU>:-Wno-error=free-nonheap-object>>
      $<BUILD_INTERFACE:$<$<CXX_COMPILER_ID:GNU>:-Wno-error=maybe-uninitialized>>)
  endif()
endif()

# WebSocket for engine/core's server.
if(NOT PAPERBOAT_CORE_ONLY)
set(USE_TLS OFF CACHE BOOL "" FORCE)
set(USE_ZLIB OFF CACHE BOOL "" FORCE)
set(IXWEBSOCKET_INSTALL ${PAPERBOAT_INSTALL} CACHE BOOL "" FORCE)  # the SDK links it: core uses it privately
FetchContent_Declare(ixwebsocket SYSTEM  # SYSTEM goes right after the name: CMake 3.25 reads it at the end as a URL
  URL https://github.com/machinezone/IXWebSocket/archive/refs/tags/v12.1.0.tar.gz
  URL_HASH SHA256=55f3a5d3a1a2c5f19d737c24e6aced28d1200f8f5deb45ecd8e5d46f765b5288)
FetchContent_MakeAvailable(ixwebsocket)
endif()

# Implicit solvers (solve.hpp: "cvode", "ida") from SUNDIALS (BSD-3, LLNL): CVODE and IDA only, static,
# serial, no MPI, OpenMP, LAPACK or examples. Off: the engine has only its explicit solvers.
option(PAPERBOAT_WITH_SUNDIALS "The implicit solvers cvode and ida (SUNDIALS)" ON)
if(PAPERBOAT_WITH_SUNDIALS)
  block()  # SUNDIALS' own options, set for its build (sundials_option writes them to its cache entries)
    set(BUILD_STATIC_LIBS ON)
    set(BUILD_SHARED_LIBS OFF)
    foreach(package ARKODE CVODES IDAS KINSOL)
      set(SUNDIALS_ENABLE_${package} OFF)
    endforeach()
    set(SUNDIALS_ENABLE_CVODE ON)
    set(SUNDIALS_ENABLE_IDA ON)
    foreach(off MPI OPENMP PTHREAD LAPACK KLU FORTRAN PYTHON NVECTOR_MANYVECTOR C_EXAMPLES CXX_EXAMPLES
                EXAMPLES_INSTALL BENCHMARKS ERROR_CHECKS MONITORING PROFILING DEPRECATED_WARNINGS)
      set(SUNDIALS_ENABLE_${off} OFF)
    endforeach()
    set(SUNDIALS_LOGGING_LEVEL 0)  # failures reach the engine through its error handler, not stderr
    FetchContent_Declare(SUNDIALS SYSTEM  # its headers: no warnings from them
      URL https://github.com/LLNL/sundials/releases/download/v7.9.0/sundials-7.9.0.tar.gz
      URL_HASH SHA256=13f898a27b48fe3449483f9e438a800ed545abf93bc2e2ceec2d1e00ae8db5ef
      FIND_PACKAGE_ARGS 7 CONFIG COMPONENTS cvode ida)
    FetchContent_MakeAvailable(SUNDIALS)
    if(PAPERBOAT_INSTALL)  # its BSD-3 license travels with the binaries; a system package's path isn't portable
      install(FILES "${CMAKE_CURRENT_SOURCE_DIR}/cmake/sundials/LICENSE" "${CMAKE_CURRENT_SOURCE_DIR}/cmake/sundials/NOTICE"
              DESTINATION "${CMAKE_INSTALL_DOCDIR}/sundials" COMPONENT runtime)
    endif()
  endblock()
endif()

# Boost.Math (BSL-1.0): the math package's special functions and distributions. Standalone mode
# needs no other Boost library, and it is header-only, so the blocks compile it in and the SDK
# does not have to find it.
FetchContent_Declare(boost_math
  URL https://github.com/boostorg/math/archive/refs/tags/boost-1.87.0.tar.gz
  URL_HASH SHA256=33bc8bebff5e0f929397b84b52afbe9d0202d7b4ca68dc6516b08acba5edf023
  DOWNLOAD_EXTRACT_TIMESTAMP ON)
block()  # its own test suite would flood the build
  set(BUILD_TESTING OFF)
  FetchContent_MakeAvailable(boost_math)
endblock()
if(PAPERBOAT_INSTALL)
  install(FILES "${CMAKE_CURRENT_SOURCE_DIR}/cmake/boost_math/LICENSE"
          DESTINATION "${CMAKE_INSTALL_DOCDIR}/boost_math" COMPONENT runtime)
endif()

# Eigen (MPL-2.0, header-only): the math package's matrix blocks. A private dependency of the
# toolkit: nothing in the installed headers includes it, so the SDK does not have to find it.
find_package(Eigen3 3.3 QUIET NO_MODULE)
if(Eigen3_FOUND)
  add_library(paperboat_eigen INTERFACE)
  target_link_libraries(paperboat_eigen INTERFACE Eigen3::Eigen)
else()
  FetchContent_Declare(eigen
    URL https://gitlab.com/libeigen/eigen/-/archive/5.0.1/eigen-5.0.1.tar.gz
    URL_HASH SHA256=e9c326dc8c05cd1e044c71f30f1b2e34a6161a3b6ecf445d56b53ff1669e3dec
    DOWNLOAD_EXTRACT_TIMESTAMP ON
    SOURCE_SUBDIR "cmake/do-not-build")
  FetchContent_MakeAvailable(eigen)
  add_library(paperboat_eigen INTERFACE)
  target_include_directories(paperboat_eigen SYSTEM INTERFACE "${eigen_SOURCE_DIR}")  # its own warnings aren't ours
endif()

# pocketfft (BSD-3): the signal package's FFT. A single header; nothing to build or install.
set(pocketfft_include "${CMAKE_BINARY_DIR}/third_party/pocketfft")
set(pocketfft_header "${pocketfft_include}/pocketfft_hdronly.h")
if(NOT EXISTS "${pocketfft_header}")
  file(DOWNLOAD
    https://raw.githubusercontent.com/mreineck/pocketfft/4d865cba24359b05b37da4e75aee24498c3b78e7/pocketfft_hdronly.h
    "${pocketfft_header}"
    EXPECTED_HASH SHA256=518a95c552aeaee352aa30122137cd9e135d23c91e2863d9272aaa758744c86d
    STATUS pocketfft_status TLS_VERIFY ON)
  list(GET pocketfft_status 0 pocketfft_code)
  if(NOT pocketfft_code EQUAL 0)
    list(GET pocketfft_status 1 pocketfft_message)
    message(FATAL_ERROR "pocketfft download failed: ${pocketfft_message}")
  endif()
endif()
if(PAPERBOAT_INSTALL)
  install(FILES "${CMAKE_CURRENT_SOURCE_DIR}/cmake/pocketfft/LICENSE.md"
          DESTINATION "${CMAKE_INSTALL_DOCDIR}/pocketfft" COMPONENT runtime)
endif()

# Toolkit plugins are shared objects, so the engine's archives they link must be position independent.
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
if(PAPERBOAT_SHARED_LIBS)
  set(PAPERBOAT_LIB_TYPE SHARED)
  set(CMAKE_WINDOWS_EXPORT_ALL_SYMBOLS ON)
else()
  set(PAPERBOAT_LIB_TYPE STATIC)
endif()
add_subdirectory(toolkit)
add_subdirectory(core)
# The .pbr container and its results kind (paperboat::pbr); nothing in the run needs it. paperboat-devel's library,
# built from paperboat's src/pbr at the commit below (its kinds from paperboat's docs/pbr/kinds, its tests there too);
# -DFETCHCONTENT_SOURCE_DIR_PAPERBOAT_SRC=<a paperboat checkout> builds another.
set(PAPERBOAT_PBR_COMMIT cfb6613d2529ab2468979700134f15249b8b2460)
set(PAPERBOAT_PBR_SHA256 864ff820d328eb2c30afb958d002f4ed2698e6c2a50faa6721ecd899f9fbd10e)
if(NOT PAPERBOAT_CORE_ONLY)
  FetchContent_Declare(paperboat_src
    URL https://github.com/paperboatlab/paperboat/archive/${PAPERBOAT_PBR_COMMIT}.tar.gz
    URL_HASH SHA256=${PAPERBOAT_PBR_SHA256}
    DOWNLOAD_EXTRACT_TIMESTAMP ON
    SOURCE_SUBDIR src/pbr)
  FetchContent_MakeAvailable(paperboat_src)
endif()

# Apple's libc++ up to the macOS 15 SDK (Xcode 16) still ships <stop_token> and std::jthread as
# experimental, off unless _LIBCPP_ENABLE_EXPERIMENTAL is defined; from the macOS 26 SDK they are on.
# Both are header-only there. PUBLIC: core's and the toolkit's own headers use std::stop_token
# (toolkit's block.hpp is in the run's face), so everything that includes them (tests, SDK
# stations through the exported targets) needs it too.
if(APPLE)
  include(CheckCXXSourceCompiles)
  set(_pb_jthread_src "#include <stop_token>\n#include <thread>\nint main() { std::jthread t([](std::stop_token) {}); }")
  check_cxx_source_compiles("${_pb_jthread_src}" PAPERBOAT_HAS_JTHREAD)
  if(NOT PAPERBOAT_HAS_JTHREAD)
    set(CMAKE_REQUIRED_DEFINITIONS -D_LIBCPP_ENABLE_EXPERIMENTAL)
    check_cxx_source_compiles("${_pb_jthread_src}" PAPERBOAT_HAS_JTHREAD_EXPERIMENTAL)
    unset(CMAKE_REQUIRED_DEFINITIONS)
    if(NOT PAPERBOAT_HAS_JTHREAD_EXPERIMENTAL)
      message(FATAL_ERROR "This C++ standard library has no std::jthread / <stop_token> (C++20); use Xcode 16 or later")
    endif()
    # The toolkit is not linked against core, so it needs the definition on its own target too.
    target_compile_definitions(paperboat_toolkit PUBLIC _LIBCPP_ENABLE_EXPERIMENTAL)
    target_compile_definitions(paperboat_run PUBLIC _LIBCPP_ENABLE_EXPERIMENTAL)
  endif()
endif()

if(PAPERBOAT_INSTALL)
  include(CMakePackageConfigHelpers)
  set(PAPERBOAT_CMAKE_DIR ${CMAKE_INSTALL_LIBDIR}/cmake/Paperboat)
  # Shared, the libraries are the runtime's (the binary needs them); their link names and archives are the SDK's.
  set(_pb_installed paperboat_run paperboat_toolkit paperboat_solvers paperboat_warnings)
  if(NOT PAPERBOAT_CORE_ONLY)
    list(APPEND _pb_installed paperboat_core paperboat_toolkit_host paperboat_pbr)
  endif()
  if(CMAKE_SYSTEM_NAME STREQUAL "WASI")
    # The WebAssembly SDK (paperboat#300): what a station module links besides the run core, and the function
    # that builds one, so paperboat's build image builds a station without the engine's sources.
    list(APPEND _pb_installed paperboat_wasm_options paperboat_station_entry paperboat_toolkit_plugin_module)
    install(FILES cmake/StationModule.cmake cmake/station_module_about.cmake DESTINATION ${PAPERBOAT_CMAKE_DIR} COMPONENT dev)
    install(FILES cmake/station_module/CMakeLists.txt DESTINATION ${PAPERBOAT_CMAKE_DIR}/station_module COMPONENT dev)
    # the optional toolkits for modules (paperboat#392): scripts/build_wasm_toolkits.sh builds them against this SDK
    install(FILES cmake/toolkit_module/CMakeLists.txt DESTINATION ${PAPERBOAT_CMAKE_DIR}/toolkit_module COMPONENT dev)
  endif()
  install(TARGETS ${_pb_installed} EXPORT PaperboatTargets
          OBJECTS DESTINATION ${CMAKE_INSTALL_LIBDIR}/paperboat COMPONENT dev
          ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR} COMPONENT dev
          LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR} COMPONENT runtime NAMELINK_COMPONENT dev
          RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR} COMPONENT runtime)
  install(DIRECTORY core/include/ toolkit/include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR} COMPONENT dev)
  if(NOT PAPERBOAT_CORE_ONLY)
    install(DIRECTORY ${paperboat_src_SOURCE_DIR}/include/paperboat/pbr DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/paperboat
            COMPONENT dev)
  endif()
  install(EXPORT PaperboatTargets NAMESPACE paperboat:: DESTINATION ${PAPERBOAT_CMAKE_DIR} COMPONENT dev)
  configure_package_config_file(cmake/PaperboatConfig.cmake.in ${CMAKE_CURRENT_BINARY_DIR}/PaperboatConfig.cmake
                                INSTALL_DESTINATION ${PAPERBOAT_CMAKE_DIR})
  # 0.x: a station asking for 0.1 builds against any newer 0.x (their C++ API only adds), never against 1.x
  # (SameMajorVersion; tests/sdk_version_test.cmake). 0.1 stations (the template, Articula's exports) build on 0.2.
  write_basic_package_version_file(${CMAKE_CURRENT_BINARY_DIR}/PaperboatConfigVersion.cmake COMPATIBILITY SameMajorVersion)
  install(FILES ${CMAKE_CURRENT_BINARY_DIR}/PaperboatConfig.cmake ${CMAKE_CURRENT_BINARY_DIR}/PaperboatConfigVersion.cmake
          DESTINATION ${PAPERBOAT_CMAKE_DIR} COMPONENT dev)
  # GPL-3.0-only: the notice travels with every runtime package (tar.gz, zip).
  install(FILES ${CMAKE_CURRENT_SOURCE_DIR}/../LICENSE DESTINATION ${CMAKE_INSTALL_DOCDIR} COMPONENT runtime)
endif()

# Optional toolkit packages are self-contained folders with a toolkit.toml and a
# CMakeLists.txt. The folder decides whether its dependency is available/enabled.
file(GLOB optional_toolkit_manifests CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/toolkit/*/toolkit.toml")
if(PAPERBOAT_CORE_ONLY)  # an optional toolkit is a native plugin until W2 links toolkits into the module
  set(optional_toolkit_manifests "")
endif()
foreach(manifest IN LISTS optional_toolkit_manifests)
  get_filename_component(toolkit_dir "${manifest}" DIRECTORY)
  if(EXISTS "${toolkit_dir}/CMakeLists.txt")
    get_filename_component(toolkit_name "${toolkit_dir}" NAME)
    if(NOT TARGET paperboat_toolkit_${toolkit_name})
      add_subdirectory("${toolkit_dir}" "toolkit/${toolkit_name}")
    endif()
    # Shared libs: the toolkit is also a plugin, <build>/toolkit/<name>/libpaperboat_plugin_<name>, which the
    # hosts load at runtime (toolkit/plugin.hpp) instead of linking the toolkit in.
    if(PAPERBOAT_SHARED_LIBS AND TARGET paperboat_toolkit_${toolkit_name} AND NOT TARGET paperboat_plugin_${toolkit_name})
      set(plugin_cpp "${CMAKE_CURRENT_BINARY_DIR}/toolkit/${toolkit_name}/plugin.cpp")
      file(WRITE "${plugin_cpp}" "#include <paperboat/toolkit/plugin.hpp>\n#include <paperboat/toolkit/${toolkit_name}.hpp>\n"
                                 "PAPERBOAT_TOOLKIT_PLUGIN(paperboat::toolkit::${toolkit_name}::register_${toolkit_name})\n")
      add_library(paperboat_plugin_${toolkit_name} SHARED "${plugin_cpp}")
      target_link_libraries(paperboat_plugin_${toolkit_name} PRIVATE paperboat_toolkit_${toolkit_name})
      set_target_properties(paperboat_plugin_${toolkit_name} PROPERTIES
        LIBRARY_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/toolkit/${toolkit_name}"
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/toolkit/${toolkit_name}")
    endif()
  endif()
endforeach()

# The scratchpad station (base, math, signal, and installed optional toolkits, no domain).
# Only a standalone engine build serves it; a station that pulls the engine in has its own.
if(PROJECT_IS_TOP_LEVEL AND NOT PAPERBOAT_CORE_ONLY)
  add_subdirectory(scratchpad)
endif()
if(PAPERBOAT_BUILD_TOOLS AND NOT PAPERBOAT_CORE_ONLY)
  add_subdirectory(tools)
endif()
# Stations (examples/stations/*-cpp) are projects of their own that use the engine; the
# engine never builds or reads them.

# Packages (cpack -G TGZ / DEB / RPM / ZIP): CLI-only packages (paperboat + SDK, no GUI launcher).
if(PROJECT_IS_TOP_LEVEL)
  set(CPACK_PACKAGE_NAME paperboat)
  set(CPACK_PACKAGE_VENDOR "PaperboatLab")
  set(CPACK_PACKAGE_VERSION ${PAPERBOAT_VERSION})
  set(CPACK_PACKAGE_DESCRIPTION_SUMMARY "Paperboat CLI & C++20 engine (scene, node graph, live results)")
  set(CPACK_PACKAGE_CONTACT "paperboat <noreply@github.com>")
  set(CPACK_PACKAGE_HOMEPAGE_URL "https://github.com/paperboatlab/paperboat")
  set(CPACK_PACKAGE_FILE_NAME "paperboat-${PAPERBOAT_VERSION}-${CMAKE_SYSTEM_NAME}-${CMAKE_SYSTEM_PROCESSOR}")
  set(CPACK_RESOURCE_FILE_LICENSE "${CMAKE_CURRENT_SOURCE_DIR}/../LICENSE")
  set(CPACK_GENERATOR TGZ)
  if(WIN32)
    set(CPACK_GENERATOR ZIP)
  endif()
  # One archive holds both components: the runtime (bin, share, the engine libraries) and the SDK.
  set(CPACK_COMPONENTS_ALL runtime dev)

  # Debian / RPM sort "~" before the release ("0.1.0~alpha.4" < "0.1.0"), matching SemVer prereleases.
  string(REPLACE "-" "~" PAPERBOAT_LINUX_PKG_VERSION "${PAPERBOAT_VERSION}")
  set(CPACK_DEB_COMPONENT_INSTALL ON)
  set(CPACK_DEBIAN_PACKAGE_VERSION "${PAPERBOAT_LINUX_PKG_VERSION}")
  set(CPACK_DEBIAN_PACKAGE_HOMEPAGE "${CPACK_PACKAGE_HOMEPAGE_URL}")
  set(CPACK_DEBIAN_FILE_NAME DEB-DEFAULT)
  set(CPACK_DEBIAN_RUNTIME_PACKAGE_NAME paperboat)
  set(CPACK_DEBIAN_RUNTIME_PACKAGE_SHLIBDEPS ON)
  set(CPACK_DEBIAN_RUNTIME_PACKAGE_RECOMMENDS "git, nodejs, npm")
  set(CPACK_DEBIAN_DEV_PACKAGE_NAME paperboat-dev)
  set(CPACK_DEBIAN_DEV_PACKAGE_DEPENDS "paperboat (= ${PAPERBOAT_LINUX_PKG_VERSION}), cmake (>= 3.25), g++ (>= 4:12)")
  set(CPACK_DEBIAN_DEV_PACKAGE_SHLIBDEPS OFF)
  set(CPACK_DEBIAN_DEV_PACKAGE_SECTION libdevel)

  set(CPACK_RPM_COMPONENT_INSTALL ON)
  set(CPACK_RPM_PACKAGE_VERSION "${PAPERBOAT_LINUX_PKG_VERSION}")
  set(CPACK_RPM_PACKAGE_LICENSE "GPL-3.0-only")
  set(CPACK_RPM_PACKAGE_GROUP "Applications/Engineering")
  set(CPACK_RPM_PACKAGE_URL "${CPACK_PACKAGE_HOMEPAGE_URL}")
  set(CPACK_RPM_FILE_NAME RPM-DEFAULT)
  set(CPACK_RPM_RUNTIME_PACKAGE_NAME paperboat)
  set(CPACK_RPM_RUNTIME_PACKAGE_SUGGESTS "git, nodejs, npm")
  set(CPACK_RPM_DEV_PACKAGE_NAME paperboat-devel)
  set(CPACK_RPM_DEV_PACKAGE_REQUIRES "paperboat = ${PAPERBOAT_LINUX_PKG_VERSION}, cmake >= 3.25, gcc-c++ >= 12")
  set(CPACK_RPM_DEV_PACKAGE_AUTOREQ OFF)

  include(CPack)
endif()

if(PAPERBOAT_BUILD_TESTS)  # core-only: the run core's tests alone (tests/CMakeLists.txt)
  enable_testing()
  if(CMAKE_SYSTEM_NAME STREQUAL "WASI")  # WASI has no signals: Catch2 reports a crash without its handler
    set(CATCH_CONFIG_NO_POSIX_SIGNALS ON CACHE BOOL "" FORCE)
  endif()
  FetchContent_Declare(Catch2
    URL https://github.com/catchorg/Catch2/archive/refs/tags/v3.16.1.tar.gz
    URL_HASH SHA256=d16bd1b8b2364918bd472cb216394acb93bde6784890df0d91bccfb3f28d777d
    FIND_PACKAGE_ARGS 3)
  FetchContent_MakeAvailable(Catch2)
  add_subdirectory(tests)
endif()
# paperboat_bench (#258): the engine's benchmark fixtures; its digests are a test (bench_identity).
option(PAPERBOAT_BUILD_BENCH "Build paperboat_bench, the engine's benchmark (engine/bench)" ${PROJECT_IS_TOP_LEVEL})
if(PAPERBOAT_BUILD_BENCH)
  add_subdirectory(bench)
endif()
