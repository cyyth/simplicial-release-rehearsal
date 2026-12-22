# Architecture

A map of the code for contributors: what each folder holds, how data moves, and where to make common changes.
How a part works in depth is in the [Technical Manual](docs/technical_manual.md); how Simplicial is used is in the
user docs at <https://paperboatlab.org/apps/simplicial/> (sources in [`docs/`](docs/), a Malachite hub).

## Simplicial and Paperboat

Simplicial is one app. [Paperboat](https://github.com/paperboatlab/paperboat) is the platform it runs on, a
separate product with its own repository. The word `paperboat` appears in this code with two meanings:

- **The platform.** The `paperboat` command (`paperboat app open`, `paperboat hub list`, `paperboat package
  install`), its daemon `paperboatd`, which runs Julia and Python code in containers, and its station host
  `paperboat-station`. Simplicial calls them as child processes and never links them. `PAPERBOAT_HOME` and the other
  `PAPERBOAT_*` paths are the platform's, shared by every app.
- **This engine's own names.** The CMake project, the C++ namespaces and targets (`paperboat::run`,
  `paperboat::core`, ...), the headers under `include/paperboat/`, the build options (`PAPERBOAT_BUILD_TESTS`), the
  binaries `paperboat-scratchpad`, `paperboat-catalog` and `paperboat-toolkit`, the page protocol `paperboat/0` and
  the page server's routes under `/__paperboat/`. All of these are Simplicial's code.

The C++ names are the station SDK's: toolkits, C++ stations and Articula's generator compile against the `paperboat::`
namespaces, the `<paperboat/...>` headers, `find_package(Paperboat)` and the `paperboat::` targets, so renaming them
needs a compatibility path for those (paperboat#475).

The engine's command-line program is `simplicial-engine` (source `engine/tools/simplicial_engine.cpp`), and users reach it
as `simplicial <command>` through `bin/simplicial`; its help and messages say so. Paperboat's CLI also runs the commands
`commands.toml` lists (`paperboat run pendulum` runs `bin/simplicial run pendulum`).

## Folders

| Folder | What it holds |
| --- | --- |
| `engine/` | The C++20 engine: libraries, binaries, tests and the benchmark ([engine/README.md](engine/README.md)) |
| `engine/toolkit/` | The station SDK, the descriptor loader, variables and expressions, solvers, the built-in toolkits, installers |
| `engine/core/` | Stations, the graph compiler and run loop, the station ABI, the `paperboat/0` server, records, processes |
| `engine/tools/` | `simplicial-engine`, `paperboat-catalog`, `paperboat-toolkit`, and `new`'s templates (`templates/`) |
| `engine/scratchpad/` | The scratchpad station: the built-in toolkits and no domain |
| `engine/cmake/` | Vendored dependencies (SUNDIALS, pocketfft, Boost.Math) and the CMake for station modules and toolkit plugins |
| `engine/tests/` | The Catch2 suites and the test stations |
| `engine/bench/` | `paperboat_bench`, the run core's benchmark and bit-for-bit check ([its README](engine/bench/README.md)) |
| `protocol/` | The protocol's JSON schemas, the TypeScript generator and the conformance checks ([protocol/README.md](protocol/README.md)) |
| `web/` | The page: React on `@paperboatlab/ui` (the shared UI kit), built by esbuild into `web/dist/` |
| `bin/simplicial` | The app's entry point: `paperboat app open` runs it, and it hands every command to the engine |
| `commands.toml`, `addons.toml` | The commands and package kinds Simplicial adds to the `paperboat` command |
| `scripts/` | Everything CI runs, runnable locally ([scripts/README.md](scripts/README.md)) |
| `docs/` | The user docs and the Technical Manual: a Malachite hub (Markdown notes), exported by `malachite hub site` for the paperboatlab.org site and read in Malachite reader; `docs/export/` is generated from the code |

## Data flow

```text
 page (web/)                    engine: simplicial-engine web start  /  a station process
 ───────────                    ──────────────────────────────────────────────────────────
 App.tsx ── engine.ts ──── paperboat/0 (JSON over WebSocket) ────▶ Session (session.cpp, serve.cpp)
    │                                                                    │ asks its Page (page.cpp)
    │                                                                    ▼
    │                             descriptor.toml ──▶ Station ──▶ graph compiler ──▶ Run on a worker thread
    │                                                                    │ signal, scene.patch, log
    ◀──────────────────────────────────────────────────────────── records ◀┘
    │
    └── HTTP /__paperboat/... (same port) ──▶ page server: workspace, hubs, files, packages ──▶ `paperboat` CLI
```

1. A station is a `descriptor.toml` plus its domain code (C++, or Julia and Python run in `paperboatd`'s runtimes).
   The engine loads it and sends the page everything domain-specific over the protocol: the catalog of blocks, the
   starter graph, the scene and the variables. The page holds no domain knowledge.
2. The user edits a flow on the page. On Run the page sends `graph.run`. The engine resolves variables, builds the
   station objects, compiles the graph and runs it on a worker thread.
3. The run streams `signal` samples and `scene.patch` updates back, and leaves a record; its samples and what made it
   are written as a results file (`.pbr`) in the engine's cache as it goes (`results_sink.cpp`).
4. The page server answers plain HTTP on the same port for what is not a run: the workspace, files in hubs,
   examples, packages and toolkits. For most of these it asks the `paperboat` command.

The protocol messages are listed in [protocol/README.md](protocol/README.md); the page server's routes are in the
[Technical Manual](docs/technical_manual.md), "The page server's routes".

## The engine

The engine has two halves. The **run core** computes every number of a run and builds natively and for WebAssembly.
The **host** does everything that touches the computer and is native only. A test fails when a run core file
includes a host header. The Technical Manual's "The run core and the host" has the target table.

| Target | Folder | Owns |
| --- | --- | --- |
| `paperboat::toolkit` (run core) | `engine/toolkit/` | The SDK types (`Block`, `Step`, `StationObject`, `Model`: `block.hpp`, `model.hpp`, `station.hpp`), `descriptor.cpp`, `variables.cpp`, `expression.cpp`, `registry.cpp`, the built-in toolkits in `src/<package>/` |
| `paperboat::solvers` (run core) | `engine/toolkit/` | `solve.cpp` (the explicit solvers), `implicit.cpp` (SUNDIALS CVODE and IDA) |
| `paperboat::run` (run core) | `engine/core/` | `station.cpp`, `graph.cpp` (sorting, loops), `run.cpp` and `executors.cpp` (the run loop), `cache.cpp`, `analysis.cpp`, `sample.cpp`, `system.cpp` (the station ABI), `page.cpp` (what the page asks a station to compute), `flow_file.cpp` |
| `paperboat::toolkit_host` (host) | `engine/toolkit/` | `installer.cpp` (toolkit and app installs), `platform.cpp`, `plugin.cpp` (optional toolkits as plugins), `wasm_plugin.cpp` (loads a toolkit's `<name>.plugin.wasm` on Wasmtime when the build has `PAPERBOAT_WASMTIME`), `self.cpp`, `update.cpp` |
| `paperboat::toolkit_plugin_module` | `engine/toolkit/` | `plugin_module.cpp`: a toolkit built as a WebAssembly plugin, `<name>.plugin.wasm`, exporting the toolkit plugin ABI (`include/paperboat/plugin.h`; its wire format in `plugin_wire.cpp`, in the run core) |
| `paperboat::core` (host) | `engine/core/` | `session.cpp` and `serve.cpp` (the `paperboat/0` session and a station's WebSocket and HTTP server), `web/` (the page server, `page_server.cpp`, with its routes by subject: `hub_routes.cpp`, `package_routes.cpp`, `station_routes.cpp`, `workspace_routes.cpp`; and `http.hpp`, what both servers' HTTP answers share), `record.cpp`, `results_sink.cpp` (every run's results file, spooled in the engine's cache: `results.hpp`), `process.cpp` and `process_win.cpp` (child processes), `station_manager/` (StationManager's functions, a file per subject: `ports.cpp`, `records.cpp` (running and starting stations' records, `status`), `builds.cpp` (C++ stations, the station host), `environments.cpp` (Python and Julia), `lifecycle.cpp` (finding, running, stopping a station), `web_app.cpp`, `check.cpp`, `package.cpp`; `common.hpp`, what they share), `remote.cpp` (Julia and Python stations), `hubs.cpp`, `workspace.cpp`, `examples.cpp`, `subsystems.cpp`, `main.cpp` (a station's command line) |

`paperboat::pbr` (host) is the `.pbr` container and its results kind (Paperboat's `docs/pbr/`): `pbr.hpp`
(`Container`, `Writer`, `rewrite`, the number spelling, the CSV dialect, the canonical manifest, its own zip) and
`results.hpp` (`Results`, `ResultsWriter`). It is paperboat-devel's library, built from paperboat's `src/pbr` at the
commit in `engine/CMakeLists.txt` (`PAPERBOAT_PBR_COMMIT`), and held to the conformance fixtures there.

A station's **module**, `station.wasm`, is its own code built with the run core for WebAssembly
(`core/src/station_module.cpp` is its entry; `engine/cmake/StationModule.cmake` and `engine/cmake/station_module/`
build it). The Technical Manual covers the station ABI, the module and how a `.pst` carries it.

Each built-in toolkit is one folder, `engine/toolkit/src/<package>/`: a `toolkit.toml`, its docs in `docs/`, and one
folder per block with its C++ and, for a monitor, a `web/` part that draws its instrument on the Board
([engine/toolkit/README.md](engine/toolkit/README.md)).

## The page

`web/src/main.tsx` loads the settings and the toolkits' web parts, then renders `App.tsx`.

| Module | Owns |
| --- | --- |
| `App.tsx` | The window: the bar, the Station, Flow and Board pages, the Variables card, dialogs, and the one-file workflow (open, save, the station page) |
| `Bar.tsx` | The window's bar: the lockup, the menus, the workspace well, the view mode, the Console key, Notifications, the Panels key, folded by the kit's `useBarFit` when out of room |
| `searchItems.ts` | Ctrl K's items: the commands, blocks, stations and variables it lists, in order (pure, tested) |
| `engine.ts` | The one WebSocket to the engine and the reducer over every server message (`useEngine`) |
| `state/` | The page's shared state: one reducer over its parts, given by one context (`PageProvider` around `App`, `usePage()` inside, `page.tsx`). Each part is a pure module with its own test: `dialogs.ts` (which dialog is open, and what Settings, the search and Toolkits are open on), `workflow.ts` (the workflow's dialogs and what each holds: the pickers over a hub, Open's asks and the types it offers, Unsaved, a typed folder, Make a package, Switch app; `useWorkflow()` gives them with their setters), `layout.ts` (the view mode, Navigator's page and the panels each mode hides, kept between visits; `useLayout()`) |
| `protocol.ts` | The protocol's types, generated from `protocol/schema/` (never edit it) |
| `menus.ts` | The command registry: the menu bar, Ctrl K and the shortcuts all read it |
| `windowLayout.ts` | The window's geometry: the row the panel fit folds in each view mode, the modes' sketches, and the modes' and panels' names (pure, tested) |
| `flow/` | The Flow canvas on React Flow: `flowModel.ts`, `flowGraph.ts` (canvas to `Graph`), `groups.ts` and `pss.ts` (subsystems), `FlowPanel.tsx` (its panel: the file and its counts, Arrange, Add block), `FlowEditor.tsx`, `BlockLibrary.tsx`, `MaskDialog.tsx`, `SampleTimes.tsx`, `runMarks.ts` (what the last run marks on it), `pickBlock.ts` (a block picked from elsewhere, selected alone on its level), `subsystemFiles.tsx` (`useSubsystemFiles`: the .pss files it holds by link, saved, read, placed and located, with their picker) |
| `board/` | The Board, on the kit's (`@paperboatlab/ui/board`: the grid, Arrange, tabs): `boardLayout.ts` (a monitor as a card; the layout held in the project, saved in the `.psf`), `boardWiring.ts`, `BoardPanel.tsx` (its panel: the tabs, the hidden drawer's readouts, Arrange), `Board.tsx` (each card's face, the Console's frame), `host.ts` (the instrument registry), `toolkits.ts` (loads the toolkits' web parts) |
| `station/` | The Station page: `StationPanel.tsx` (its panel: head, tools, and `useStationView`, 3D or Graph and the floor grid), `StationPage.tsx` (3D and graph views), `stationEdits.ts`, `Scene3D.ts` |
| `Variables.tsx`, `variableEdits.ts` | The Variables card, including live variables from Julix (a separate app) |
| `project.ts`, `projectSession.ts`, `stationLink.ts`, `saving.ts` | The flow file (`.psf`): diff from the station's starter and back, saved state, opening a flow on its station, what Save writes |
| `hubs.ts`, `MakePackage.tsx`, `make.ts`, `needs.ts` | The page server's HTTP routes: workspace, hubs, examples, packages, a flow's missing toolkits |
| `traces.ts`, `replay.ts`, `ReplayBar.tsx` | Each monitor's history, and replaying a run's scene |
| `RunNotch.tsx`, `runNotch.ts`, `runLength.ts`, `RunSettingsDialog.tsx`, `runSettings.ts` | Starting and stopping a run, its length and its solver settings |
| `Review.tsx` | E4's review: a file's changes that don't fit the station it opens on, each kept or removed |
| `locks.ts` | Why the flow can't be edited (a run, no station, an example, inside a linked group) or run, in the page's words (pure, tested) |
| `splash.ts` | What the splash says while the window waits for its station: installing toolkits, a failed start, connecting (pure, tested) |
| `StationSplash.tsx` | The window while it waits for its station: the kit's Splash in `splash.ts`'s words, Install for the toolkits the start failed for, Open without a station |
| `stationStart.ts` | `useStationStart`: while the window waits for its station, its start polled: failed and why, the toolkits it failed for, and installing them |
| `stationSwitch.ts` | The window on another station: the page loads itself again on it (started first if need be) with the flow to open in its address; an example's window on its folder's station; a flow opened without a station |
| `workspace.ts` | `useWorkspace`: the window's folder or hub, the user's home, the recent list, the hubs known and the one on its way (`hubIn`, `closingOf` pure, tested) |
| `hubFiles.tsx` | `useHubFiles`: the hub's files in the kit's flyout over the bay and its other apps (Switch app…), each file opened here or in its app (paperboat-ui#129); the files chosen for Make a package |
| `exampleOffer.ts` | `useExampleOffer`: the examples the window knows, and opening one; one of a package you don't have is offered first, then installed and opened |
| `exampleCopy.ts` | `useExampleCopy`: an example's window copied into a folder of yours (its banner's Copy), and a save there refused with Copy offered |
| `ProjectNotice.tsx` | The question before the open flow is replaced (E1's Can't find, E5's Open it on its station), its answers as keys |
| `flowNotices.ts` | The questions before a flow opens on a station that isn't this window's (E1, E5, #263, Find the station…'s other station, a .pst picked), their answers handed in (pure, tested) |
| `WorkflowDialogs.tsx` | The workflow's dialogs: the pickers over a hub (Find the station…, Open file…, Save as…), Open's asks, Connect to a hub, the typed paths, Make a package, the example offer; what each answer does is `App`'s, handed in |
| `unsaved.tsx` | `useGuard`: a step that replaces or closes the open flow waits for Save or Don't save when it has changes; `UnsavedAsk`, the kit's Unsaved that asks |
| `pageKeys.ts` | `usePageKeys`: the page's own keys beside the registry's shortcuts: Esc cancels a run, else leaves a replay; `/` quick add; F1 the docs (`pageKey` pure, tested) |
| `servedFlow.ts` | `useServedFlow`: the flow file the station was started with, opened once per page, a reload of the tab included (`firstTime` pure, tested) |
| `openOnStart.ts` | `useOpenOnStart`: the flow the address asks for (`?open=`), opened once the station has said hello, on the flow's own station, or without one (`openNow`, `afterOpen` pure, tested) |
| `fileNeeds.tsx` | `useFileNeeds`: what a subsystem file on the canvas needs and you haven't, as the kit's NeedsNotice at the top of the bay (rows from `needs.ts`), its installs, and the station restarted after them |
| `AboutWindow.tsx` | Help › About Simplicial: this build, the station it works on, and the engine's libraries it credits |
| `SettingsWindow.tsx`, `Toolkits.tsx`, `StationPicker.tsx`, `stations.ts` | Settings, the Toolkits window, choosing a station |
| `StationPage.tsx`, `stationPage.ts`, `importFlow.ts` | The station page, the window's start area once a station runs: the station, Choose a station…, Open .pst…, New blank flow, what it provides, the flows of the open folder or hub on it newest first (`stationPage.ts`), Start's keys and recent lists, and Import a flow… (`importFlow.ts`: what the picked file is, whether its station is in the hub; pure, tested) |
| `docs.ts`, `messages.ts`, `news.ts` | Help ids for F1, the message catalogue (the page's toasts and the engine's errors), toasts |

The logic that needs no React lives in its own `.ts` files and is tested in `web/test/` (`npm test`). The end-to-end
tests in `web/e2e/` drive the built page in a headless Chromium against the engine (`npm run e2e`); each starts its
station, page server and browser with `startApp` from `web/e2e/harness.ts`, and stops them with its `stop`. They wait
on conditions: the page's `until` and `settled` (nothing moving), and `waitFor` for a file or a server; a fixed
`sleep` is only for "nothing must happen in this time", and says so.

## Rules the code keeps

1. **No domain knowledge in the page.** Everything domain-specific arrives over the protocol.
2. **Equipment and procedure are apart.** Equipment and initial conditions belong to `StationObject`s; a flow acts on
   one only through its linked block.
3. **Loops are not errors.** A cycle through a block without direct feedthrough is fine; any other cycle is an
   algebraic loop, which the graph compiler groups and solves, never rejects.
4. **One engine.** Protocol, descriptors, variables, expressions, sorting and pacing are implemented once, in C++. A
   Julia or Python station implements only its blocks, steps, objects and models (`remote.cpp`).
5. **Dependencies point one way.** `engine/toolkit` never depends on `engine/core`; the run core never depends on the
   host, a process, a plugin or the OS; only `serve.cpp` and `web/` touch WebSockets. A run emits through a callback and a
   records sink.
6. **The NaN rule.** The run core never reads a NaN's sign or payload: compare with `toolkit::same_number`, print
   with `toolkit::number_text`. `scripts/nan_lint.py` checks it.
7. **Variables are resolved before construction.** No `Block` or `StationObject` exists before its `{"var"}` and
   `{"expr"}` references are resolved. Live variables from another app never reach a flow file.
8. **Threads.** A session handles messages on the socket thread and runs each `Run` on a `std::jthread`; keys and
   live variables change only between steps.
9. **A toolkit is one folder**, and nothing in it points outside it.
10. **Every run leaves a record**, and a block reports only through its `Context`.
11. **A station's environment is its own.** It never inherits the host's `PYTHONPATH`, `JULIA_*` and the like.
12. **The schema is the source of truth.** `protocol/schema/paperboat-0.schema.json` defines every message.
13. **A `.pst` is the station; a `.psf` holds only what differs from it.** The engine (`flow_file.cpp`) and the page
    (`project.ts`) read a `.psf` the same way: change one, change both.
14. **An example is read-only.** Nothing Simplicial does writes into an example's folder.
15. **A step looks nothing up by name.** `Run::plan` resolves the wiring once; `engine/bench` checks the speed and
    that the WebAssembly results stay the same bit for bit.

## Where to change X

| To change | Look in |
| --- | --- |
| A built-in block | `engine/toolkit/src/<package>/<block>/` (its C++, and `web/` for an instrument); the package's docs in `engine/toolkit/src/<package>/docs/` |
| A protocol message | `protocol/schema/paperboat-0.schema.json`, then `python3 protocol/gen_ts.py` regenerates `web/src/protocol.ts`; the engine side in `session.cpp`, the page side in `engine.ts` |
| How a graph is sorted or run | `engine/core/src/graph.cpp`, `run.cpp`, `executors.cpp`; check `scripts/bench.sh` before and after |
| A solver | `engine/toolkit/src/solve.cpp`, `implicit.cpp` |
| The toolkit plugin ABI | `engine/toolkit/include/paperboat/plugin.h`, `src/plugin_wire.cpp`, `src/plugin_module.cpp`; `paperboat_add_toolkit_plugin` in `engine/cmake/StationModule.cmake`; the host's loader in `src/wasm_plugin.cpp`; tests in `engine/tests/plugin_module_test.cpp` and `wasm_plugin_test.cpp` |
| The descriptor format | `engine/toolkit/src/descriptor.cpp`, and [Stations](docs/stations.md) |
| A page server route | its line in the route table (`hub_routes()` in `engine/core/src/web/hub_routes.cpp`, or `serve_files` in `page_server.cpp`: path, exact or prefix, guard, handler), the handler in the subject's `*_routes.cpp`, `hubs.cpp`, `workspace.cpp`; the page's client in `web/src/hubs.ts` |
| Julia and Python stations | `engine/core/src/remote.cpp`; tests in `engine/tests/remote_test.cpp` and `engine/tests/remote-stations/` |
| A `simplicial` command | `commands.toml` (what users see), `bin/simplicial`, `engine/tools/simplicial_engine.cpp` |
| A menu item or shortcut | `web/src/menus.ts`, then `npm run docs:export` (the docs list the keys) |
| A message the user sees | `web/src/messages.ts`, then `npm run docs:export`, which also writes the engine's `said.hpp` |
| A block's docs page | its catalog (description, ports, params) and its folder's `doc.rst`; `web/scripts/toolkitDocs.ts` makes the toolkits' docs hub from them (`npm run docs:toolkits`) |
| The Flow canvas, Board or Station page | `web/src/flow/`, `web/src/board/`, `web/src/station/` |
| The flow file format | `web/src/project.ts` and `engine/core/src/flow_file.cpp` together, and [Flow files](docs/flow_files.md) |
| A CI step | the script in `scripts/` and `.github/workflows/ci.yml` |
| The version | `package.json` and `engine/CMakeLists.txt` together (`scripts/check_version.py` checks them) |
| A release | push a tag `v<version>`: [release.yml](.github/workflows/release.yml) packs it with `scripts/pack.sh` |
| The docs | `docs/`, a Malachite hub (Markdown notes; `toctree` blocks for the contents, `help:` front matter for the help ids, `reference` blocks drawn from `docs/export/`), exported by `malachite hub site` (CI's `docs` job, then `scripts/docs-offline.ts`); a fix to the released version's docs goes on the `release` branch, as the [site's routine](https://github.com/paperboatlab/paperboatlab.github.io#release-branches-docs-fixes-after-a-release) says |
