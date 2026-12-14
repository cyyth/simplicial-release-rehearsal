# scripts

What CI runs, runnable locally with the same flags. Builds and tests are niced (`nice -n 15`) and use two jobs
unless `JOBS` says otherwise (CI sets `JOBS=4`). A build goes through ccache when it is installed.

## Checks

Run `npm run check` before every commit: the formatters' check, the linter and the type check, in a few seconds and
offline once `npm ci` has run. CI's `checks` job runs the same command. `npm run format` rewrites the files it
complains about (Biome for TypeScript, JavaScript, CSS and JSON; clang-format for C++); `npm run lint:fix` applies
the linter's safe fixes. `npm run format:check` and `npm run lint` run one half. The rules are in `biome.jsonc`,
`.clang-format` and `.clang-format-ignore`; lint warnings are the baseline still to fix, and only errors fail.

| script | what | when |
| --- | --- | --- |
| `build.sh [<cmake args>]` | configure and build the engine into `engine/build` (`BUILD_DIR`, `BUILD_TYPE`, `TARGET`) | before the tests or the e2e: `scripts/build.sh -DPAPERBOAT_BUILD_TESTS=ON` |
| `build_wasm.sh [<cmake args>]` | the run core (`paperboat_run`, `paperboat_toolkit`, `paperboat_solvers`, SUNDIALS) for `wasm32-wasip1` into `engine/build/<preset>` (`BUILD_DIR`: relative to the checkout, or absolute), with the `wasm` preset (`PRESET`; `wasm-tests` adds `paperboat_core_tests`); the toolchain is `WASI_SDK_PREFIX`'s, else `wasm_toolchain.sh`'s | CI's `wasm` job (#255) |
| `test_wasm.sh [<ctest args>]` | the run core's tests (`paperboat_core_tests`) as WebAssembly under the pinned Wasmtime, in `engine/build/wasm-tests` (`BUILD_DIR`); no sandbox needed, they touch no host | after `PRESET=wasm-tests build_wasm.sh`; CI's `wasm` job |
| `bench.sh [<paperboat_bench args>]` | the engine's benchmark (`engine/bench`, #258) natively and under Wasmtime (60 s of each fixture by default, the median of 7 runs), and a Markdown table of both with their ratio and whether the bits match; `NATIVE_ONLY=1` skips WebAssembly; the raw lines go to `engine/build/bench` (`OUT`) | by hand; every E1 PR reports its table |
| `wasm_toolchain.sh [<dir>]` | download the pinned wasi-sdk 34 and Wasmtime 48.0.11 (with `WITH_C_API=1`, its C API too) into `<dir>` (`WASM_TOOLS`, default `~/.cache/simplicial-wasm`), checked by sha256, and print `WASI_SDK_PREFIX=` and `WASMTIME=` (and `WASMTIME_C_API=`) | `build_wasm.sh`; CI appends its output to `$GITHUB_ENV` |
| `build_station_module.sh <station dir> [<out dir>]` | a station's module, `station.wasm`, from its folder as it is (`main.cpp`, `domain/*.cpp`, `domain/*.c` compiled as C), into `<out dir>` (default `<station dir>/build-wasm`); prints its path. Toolkits to link in: `STATION_TOOLKITS` (names, found in `STATION_TOOLKIT_DIRS` and the SDK's `toolkits/`, or static WebAssembly libraries); against an installed SDK: `PAPERBOAT_SDK` | by hand; `paperboat module build` builds it in Paperboat's build image instead (#256, paperboat#300) |
| `build_wasm_sdk.sh <prefix>` | the run core for `wasm32-wasip1` installed as the WebAssembly SDK under `<prefix>` (libraries, headers, the module's entry, `lib/cmake/Paperboat`), built in `engine/build/wasm-sdk` | paperboat's build image (paperboat#300) |
| `build_wasm_deps.sh <prefix> <dependency>...` | the optional toolkits' dependencies (`osqp`, `opencv`: OpenCV's core, imgproc and imgcodecs, `nlopt`) for `wasm32-wasip1`, pinned by sha256, installed under `<prefix>` (an SDK's) | paperboat's build image (paperboat#392) |
| `build_wasm_toolkits.sh <sdk prefix> <toolkit folder>...` | optional toolkits (each one's `engine/toolkit/<name>`, after those it needs) as WebAssembly static libraries against that SDK, into its `toolkits/<name>` | paperboat's build image (paperboat#392) |
| `test_wasm_sdk.sh` | builds the test station's module against the SDK, then again with the SDK and the station moved: the same bytes, no paths; drives it through the station ABI | CI's `wasm` job |
| `wasmtime.sh [<dir>]` | download Wasmtime 48.0.11's C API for this platform (Linux, macOS, Windows; x86_64, arm64), checked by sha256, and print its folder, for `-DPAPERBOAT_WASMTIME=`: the engine then loads toolkits' WebAssembly plugins | CI's `engine` job, `release.yml` (#412) |
| `test_wasm_plugins.sh` | the test toolkit as `abitest.plugin.wasm`, loaded and run by a native build with Wasmtime (`paperboat_wasm_plugin_tests`): the same records as the toolkit compiled in natively; then the cost per call into a plugin, printed | CI's `wasm` job (#412) |
| `test_station_module.sh` | the test station (`engine/tests/module-station`) as `station.wasm`, driven through the station ABI by a native host on Wasmtime's C API (`engine/tests/module-host`) | CI's `wasm` job (#256) |
| `test_wasm_toolkits.sh <cart-pole folder>` | the SDK, the dependencies and the three toolkits at their releases, then the cart-pole's and the opencv parts counter's modules, each starter run in the native test host | CI's `wasm` job (paperboat#392) |
| `test_station_host.sh` | QA's stations (`engine/bench/stations`) started by `simplicial-engine run` in Paperboat's station host, `paperboat-station`, built from paperboat at a pinned commit against this engine as the SDK; headless and live, each run's records bit for bit the module's own (`engine/bench/identity.txt`), checked by `station_host_check.py` | CI's `station-host` job (paperboat#301) |
| `build_station_host.sh <dir>` | `paperboat-station` built from paperboat at a pinned commit against this engine as a static SDK, with `simplicial-engine`; prints `STATION_HOST=` and `STATION_ENGINE=`. Linux and macOS, x86_64 and arm64 | `test_station_host.sh`, `parity.yml` |
| `parity_modules.sh <out dir>` | the parity fixtures' station modules (`engine/bench/stations`), built once with the pinned toolchain, with their descriptors and `SHA256SUMS` | `parity.yml` (#257) |
| `parity_run.py --host <paperboat-station> --modules <dir> --out <file>` | each parity fixture's module run headless in `paperboat-station` on each of its solvers; the digests written for `parity_compare.py`, each also checked against `engine/bench/identity.txt` | `parity.yml`, on each platform |
| `parity_compare.py --expect <n> <files>…` | every platform's digests against every other's and `identity.txt`; fails on any difference, a missing fixture, or fewer than `<n>` platforms | `parity.yml`'s last job |
| `test.sh [<ctest args>]` | the engine's tests (ctest), in a sandbox (`sandbox.sh --`); run directly or by ctest, `paperboat_tests` refuses outside one | after `build.sh -DPAPERBOAT_BUILD_TESTS=ON` |
| `check_bare_host.sh` | `check` on a bare Fedora host: no websockets or jsonschema, the protocol's conformance, a new C++ station | in `fedora:43` (CI); it fails on a machine with either module |
| `changed.sh <name>=<paths>...` | whether a group of paths changed since the base (`BASE`), as `<name>=true\|false` | CI's `Changed paths`: what a pull request must run (everything when it is labelled `full-ci`) |
| `check.sh` | the C++ part of `npm run check`: `clang_format.sh --check` | `npm run check`, so CI's `checks` job |
| `clang_format.sh [--check]` | every tracked C++ file through the pinned clang-format (`node_modules/.bin`, after `npm ci`) with `.clang-format`, skipping `.clang-format-ignore`'s; rewrites them, or with `--check` names those that differ | `npm run format`, `npm run format:check` |
| `check_workflows.py` | every workflow parses as YAML and has jobs, and every `uses:` is pinned to a commit SHA | CI (Protocol types current); before you push a workflow change |
| `docs-offline.ts <export>` | the docs hub's export (`malachite hub site docs <export> --check`, as a release ships it for F1) reads with no connection: no page, stylesheet or script loads from another host and every help page goes on inside the export; then, in Chrome (set `CHROME`) with every other host refused, the reader draws, moves between pages, searches, follows a link to a heading, shows each theme's picture (when a page has a pair) and lands a help id on its page and heading. Prints the export's size; run it with `node` | CI's `docs` job |
| `check_version.py [--tag v<version>] [--self-test]` | one version (#300): the engine's (`engine/CMakeLists.txt`, `project(... VERSION)` and `PAPERBOAT_PRERELEASE`) is `package.json`'s, and a release tag is both | CI (Protocol types current); `release.yml` with the tag; after a version bump |
| `nan_lint.py [--self-test]` | the NaN rule (#255): the run core (what builds for WebAssembly) never reads a NaN's sign or payload (`signbit`, `copysign`, bit casts, `memcpy`, `std::hash<double>`, printf of a double, `"-nan"`); `// nan-ok: <why>` allows one use | CI (Protocol types current) |
| `pack.sh <folder> [<build>]` | the release tarball's folder | release.yml |
| `release_readme.py <checkout> <folder>` | the tarball's README: the checkout's, naming this version and the Paperboat it needs (`MIN_PAPERBOAT`), its links to what the tarball lacks pointing at GitHub | `pack.sh`; `release_test.sh` checks it |
| `check_bundle.py` | no optional toolkit in a release artifact | `--help` |
| `package_station.py` | pack and verify a station package (.pst); packs a station's module (`station.wasm`, with its `station.wasm.json`), never one built from older sources, and names it in `PACKAGE.json`'s `module` (#256); for a C++ station it builds a missing or stale one first with `paperboat module build`, and refuses without podman or docker (paperboat#300) | `--help` |
| `sandbox.sh -- <command>...` | a command against a private podman store, paperboatd (`PAPERBOAT_RUNTIME_DIR`), `PAPERBOAT_HOME`, `XDG_DATA_HOME`, `XDG_STATE_HOME`, `XDG_CONFIG_HOME`, `TMPDIR` and `HOME` (new hubs' `~/Documents/paperboat`, `XDG_DOCUMENTS_DIR`): the sandbox you are in, else this checkout's own in `~/.cache/pbs/<id>`, with its `XDG_RUNTIME_DIR` in `/run/user/<uid>/pb-sandbox` (paperboat's `scripts/sandbox.sh`, kept the same) | `npm test`, `npm run e2e` and `test.sh` run in it; a test that starts paperboatd refuses to run outside one (`sandbox.sh --check`) |
| `sandbox-test.sh` | the guard's own test: with nothing set, `--check` refuses and `--` makes a sandbox where nothing is yours | `npm test` (`web/test/sandbox.test.ts`) |

A sandbox you name (`sandbox.sh <dir> ...`) must be short and outside the checkout: Chromium refuses to start when the
real path of its profile folder is over about 50 characters ("Socket path too long": the e2e says so, with what the
browser printed), and a sandbox inside the checkout makes the e2e's stand-in CLI and ctest's installed-package test
find the checkout's own files. The default, `sandbox.sh --` (`~/.cache/pbs/<id>`), is both.
