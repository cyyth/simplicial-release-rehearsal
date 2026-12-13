Technical Manual
================

The engine speaks ``paperboat/0`` to the page: JSON over WebSocket, plain HTTP on the same port.

.. note:: Not written yet: the protocol lifecycle (``hello``, ``catalog``, ``scene``, ``graph.load``,
   ``station.load``, ``variables.load``, ``graph.run``), scheduling and cycles, ``scene.patch``,
   run records and fault containment.

The run core and the host
-------------------------

The engine is two halves (`simplicial#255 <https://github.com/paperboatlab/simplicial/issues/255>`_). The
**run core** computes every number in a run. The **host** does everything that touches the computer.
The run core also builds for WebAssembly (``wasm32-wasip1``), so Simplicial and Julix can run a station's
numbers as one module with the same bits on every platform. The host always stays native.

.. list-table::
   :header-rows: 1
   :widths: 22 40 38

   * - CMake target
     - What
     - Builds for
   * - ``paperboat::run``
     - The station, the graph compiler, the cache, the run loop and its executors, analyses
     - Native and WebAssembly
   * - ``paperboat::toolkit``
     - The SDK's types, the descriptor, variables and expressions, the built-in blocks (Eigen, Boost.Math,
       pocketfft)
     - Native and WebAssembly
   * - ``paperboat::solvers``
     - The explicit solvers, and SUNDIALS CVODE and IDA (static, serial)
     - Native and WebAssembly
   * - ``paperboat::toolkit_host``
     - The toolkit and app installers, the platform layer (processes, users, signals), updates, the plugin
       loader
     - Native only
   * - ``paperboat::core``
     - The ``paperboat/0`` session and server, run records, hubs, the workspace, examples, processes, the
       station manager, remote stations; it links all of the above
     - Native only
   * - ``paperboat::pbr``
     - The ``.pbr`` container and its results kind (`Results files`_); needs nothing else of the engine
     - Native only

A station links ``paperboat::core`` as before. The run core never includes a host header: the ctest
``run_core_reaches_no_host`` checks this, and so does the WebAssembly build itself.

Building the run core for WebAssembly
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

.. code-block:: sh

   scripts/build_wasm.sh    # engine/build/wasm: libpaperboat_run.a, libpaperboat_toolkit.a, libpaperboat_solvers.a

``scripts/wasm_toolchain.sh`` downloads the pinned toolchain once, wasi-sdk 34 and Wasmtime 48.0.11, and checks each
archive's sha256. The build then uses ``engine/CMakePresets.json``'s ``wasm`` preset, which sets
``PAPERBOAT_CORE_ONLY``. A native build can set that option too, to build the run core alone. WebAssembly builds
compile C++ exceptions in the new encoding (``-fwasm-exceptions -mllvm -wasm-use-legacy-eh=false``) with
``-ffp-contract=off``, so the compiler fuses no multiply-add, and without threads or relaxed SIMD. Native builds keep
their flags, so their results don't change. Simplicial's numbers changed once, in 0.3.0, when it began running
stations as WebAssembly modules (W4 of `paperboat#298 <https://github.com/paperboatlab/paperboat/issues/298>`_), and
its release notes say so. A station whose optional toolkit the build image doesn't carry runs natively, with the
native toolkit plugin, until the image carries it (``StationManager::native_reason``; its hello's ``native`` says
why).

Samples as flat records
~~~~~~~~~~~~~~~~~~~~~~~

A run hands its monitors' samples out as flat records, never as JSON. A ``paperboat::core::Sample``
(``paperboat/core/sample.hpp``) holds:

- the node and the input the sample came in by, as views of the run's graph (no string of its own);
- its series: a number from 0 for the (node, input) pair, the same for the whole run, for a sink to key on;
- the time, or a run-once Graph's x or index;
- a number, a vector of doubles, or a readout's text;
- the port that names a vector's components and their units.

Samples go to a ``Records`` sink in order with the run's other messages. ``core::run`` takes the sink as its
last argument. Without one, as every native caller passes today, ``as_signal_messages`` writes each sample as
the ``signal`` message the protocol has always had, byte for byte, and a NaN as ``null``. ``signal_message``
is that writer, in its own file (``core/src/sample.cpp``). A station module can pass its own sink and hand the
records to its host through the station ABI. The writer links into the run core, because ``Run`` falls back to
it when no sink is given. A sample's ``components``, node and port point into the run's graph, so a sink reads them
before the run ends and copies what it keeps; the station ABI copies the ids and units, or sends them once per run. An ``Executor`` passes samples around
as ``Samples`` (``pass``, ``evaluate``, ``frame``, ``emit_samples``). The scene, its patches, logs and node
states are JSON.

The NaN rule
~~~~~~~~~~~~

WebAssembly fixes every bit of a result except one: a NaN's sign and payload may differ between CPUs.
The run core therefore never reads them, and with that rule a run gives the same bits on every machine
without Wasmtime's NaN canonicalisation, which is slow.

- Compare doubles with ``paperboat::toolkit::same_number`` (``paperboat/toolkit/number.hpp``). Any two NaNs
  are the same number, and everything else compares by its bits, so ``0`` and ``-0`` differ. The run cache
  uses it: a block whose input was a NaN and is a NaN again is reused.
- Print doubles with ``paperboat::toolkit::number_text(x, precision)``, printf's ``%g``, which prints any
  NaN as ``nan`` and never ``-nan``. Readouts, logs and error messages use it. Print integers with
  ``integer_text``, which takes integers only, so the compiler rejects a double where ``std::to_string``
  would print ``-nan``. Records and samples already write a NaN as ``null``.
- ``scripts/nan_lint.py`` (CI's *Protocol types current* job) reads the run core and flags ``signbit``,
  ``copysign``, ``std::bit_cast``, ``memcpy``, casts to a pointer, ``std::hash<double>``, printf of a double
  (with its format on any line of the call), ``std::to_string``, output streams (``cout``, ``cerr``,
  ``ostream``, ``stringstream``) and ``"-nan"``. A use that is fine carries ``// nan-ok: <why>`` on its
  line, any line of its call, or the line above, for example when the NaN is handled first or the value
  is a steady clock's duration.
- The rule covers our code. SUNDIALS (C, third-party) is linked into the module but not linted; as far as
  we know CVODE and IDA never branch on a NaN's sign, and W5's bit-for-bit runs on six platforms test it.

A run a step at a time
~~~~~~~~~~~~~~~~~~~~~~

A station module's host asks for each major step itself
(`simplicial#256 <https://github.com/paperboatlab/simplicial/issues/256>`_), so the clock executor's loop is a
step at a time:

- ``ClockSteps`` takes one major step per call (a pass, the station objects and the domain state advanced over
  it, a frame when one is due). The clock executor takes them all, so a native run is unchanged.
- ``SteppedRun`` is ``core::run``'s run taken a step at a time: the same messages and records in the same order,
  which ``run_steps_test.cpp`` checks for every solver, adaptive steps, events and failures. ``Run::start`` and
  ``Run::end`` are ``Run::go`` in parts.
- A stepped run runs as fast as it can (no real-time pacing, speed 0): its host keeps real time.
- Only a run on the clock is taken a step at a time. A Step flow, a run-once or a station's own executor fails
  at once and says why; those still run through ``core::run``.

A Model as a dynamical system
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

A station object that is a ``paperboat::Model`` (``paperboat/toolkit/model.hpp``) is a dynamical system:
dx/dt = f(t, x, u) is ``derivatives(t, x, in)``, and y = g(t, x, u) is ``outputs(t, x, in)``
(`simplicial#256 <https://github.com/paperboatlab/simplicial/issues/256>`_). The station ABI calls the two
directly, and a run calls them through the Model's linked block. A ``NumericModel`` has the same on arrays
(``derivatives_into``, ``outputs_into``, ``events_into``, ``take_event``, :doc:`stations`), and the Values forms
below are its adapters; ``Values`` Models are deprecated and removed at 1.0
(`simplicial#258 <https://github.com/paperboatlab/simplicial/issues/258>`_):

- **outputs(t, x, in)** gives the linked block's outputs. A run calls it at every pass, at the pass's time and
  state, and at the solver's minor steps when a continuous state reads them. It defaults to ``read()``, so a
  Model that only has ``read()`` runs as before.
- **feedthrough()** says that the outputs read the inputs (y depends on u). The linked block then gives its
  outputs after the blocks that feed it, with this pass's inputs, and a wire from its outputs back to its
  inputs is an algebraic loop, solved as any other. It defaults to false: the linked block gives its outputs
  before the pass, from the time and state alone, and ``outputs`` gets no inputs.
- **states()** names the states in the order of ``x()``, each with a unit. It defaults to ``x1``, ``x2`` … without
  units.
- **linear()** gives A, B, C and D exactly, as the toolkit's ``LinearModel``, for a Model that is linear (an
  Articula linear station). It defaults to none.
- **The discrete state**, ``d()`` (`articula#183 <https://github.com/paperboatlab/articula/issues/183>`_), holds
  what a hybrid Model keeps between events, outside x: a Modelica model's Integer, Boolean and discrete Real
  variables, its held relations and its when-conditions, each as a double.

  - The constructor sizes and starts it through the protected ``discrete()``, and only ``on_event`` changes it,
    its values but never its size.
    ``derivatives``, ``outputs``, ``events`` and ``read`` read it through ``d()``.
  - No solver integrates it or sees it in its error control. ``states()``, ``linear()`` and the ABI's
    ``PB_STATES`` leave it out.
  - ``discrete_states()`` names its slots, ``d1``, ``d2`` … by default.
  - ``set_d()`` sets it, as a host restoring a saved state does, and refuses another size.
  - A run needs nothing more: d is constant inside a step (the run re-integrates x only, from the step's start,
    to locate a crossing), and the run restarts the solver before ``on_event``.
  - ``events()`` gives the same number of functions on every call.

Articula's generator emits ``outputs`` and ``feedthrough`` for a Modelica model, with ``states`` from its
states and ``linear`` for a linear station
(`articula#178 <https://github.com/paperboatlab/articula/issues/178>`_). For a model with events it also emits
the discrete state and its names, ``events`` and ``on_event`` (F3,
`articula#183 <https://github.com/paperboatlab/articula/issues/183>`_).

The station ABI
~~~~~~~~~~~~~~~

``paperboat/system.h`` (``PB_SYSTEM_ABI 2``) is what a station module exports, so Simplicial's station host
and JulixBase.jl run a station's systems and flows (`simplicial#256
<https://github.com/paperboatlab/simplicial/issues/256>`_). It is plain C; the run core implements it in
``core/src/system.cpp``, and a native build has it too, for tests and native hosts.

Conventions:

- **Handles and statuses.** A call that makes something returns a handle (> 0) or a status below 0
  (``PB_E_ARGUMENT``, ``PB_E_STATE``, ``PB_E_NOT_FOUND``, ``PB_E_FAILED``, ``PB_E_UNSUPPORTED``). The others
  return ``PB_OK``, ``PB_DONE`` or a status, and ``pb_error()`` gives the last error's message.
- **Text.** Text goes in as UTF-8 with its length and comes out NUL-terminated, owned by the module. The host
  writes into the module's memory with ``pb_alloc`` and frees it with ``pb_free``.
- **JSON goes in only:** a station object's props, a flow, its station and variables, and a run's settings, in
  the shapes a ``.psf`` and ``graph.run`` use. The module parses them, so every host gets the same doubles from
  the same text. Samples come out as flat records, never as JSON.
- **Nothing on stdout.** A run's logs and its other messages are read with ``pb_run_messages``.
- **Opening.** ``pb_open(descriptor)`` opens the station once from its descriptor's text, which the host hands
  in. The module asks its entry for the ``Station`` (``core::set_system_opener``).
- **Numbers cross as flat arrays of doubles** in a fixed order (states, inputs, outputs and parameters as
  ``pb_system_name`` lists them), never as maps. What is behind them (the SDK's ``Values``, the engine fast path's spans) can
  change without a new ``PB_SYSTEM_ABI``.
- **A NaN is one value.** Any double that comes out may be NaN, and under WebAssembly a NaN's sign and payload
  differ by CPU (see "The NaN rule"). A host canonicalises NaNs, or compares two doubles as equal when both are
  NaN; it never compares a NaN's bits.
- **In WebAssembly** (wasm32), every pointer and ``size_t`` is an ``i32`` offset into the module's ``memory``
  (little-endian), ``int32_t`` and ``uint32_t`` are ``i32`` and ``double`` is ``f64``. ``pb_record`` is the only
  struct that crosses: 32 bytes, 8-aligned, with node, port, kind and components at offsets 0, 4, 8 and 12, ``t``
  at 16, first at 24 and count at 28. The header lists them for a host in another language.

**A system** is a station object type whose instance is a ``Model``:

- ``pb_system_new(type, props)`` makes one with its props.
- ``pb_system_count``, ``pb_system_name`` and ``pb_system_unit`` list its states (``Model::states``), inputs and
  outputs (its linked block's ports) and parameters (its number props, in order).
- ``pb_system_kind`` says whether it is an ODE or linear, and for a linear one ``pb_system_matrices`` gives A,
  B, C and D (``Model::linear``).
- ``pb_system_start`` gives x0, ``pb_system_parameters`` the parameters' values, and ``pb_system_f`` and
  ``pb_system_g`` call ``derivatives`` and ``outputs``. ``g`` gets the inputs only with feedthrough, as a run
  gives them.

**A hybrid system** is one with events: ``pb_system_count(s, PB_EVENTS) > 0``, counted once when it is made, at
t = 0 from its start with every input at 0 (a ``NumericModel``'s ``event_count()``).

- Its kind stays ``PB_KIND_ODE``. It is never linear: ``pb_system_matrices`` gives ``PB_E_UNSUPPORTED``.
- ``PB_DISCRETE`` lists its discrete states' names and units. ``pb_system_discrete`` and
  ``pb_system_set_discrete`` get and set them, so a host saves and restores them with x. ``f``, ``g`` and the
  events read the system's discrete state as it is now.
- ``pb_system_events(t, x, u)`` gives its event functions; an event is a sign change of one. ``u`` always goes
  in.
- ``pb_system_event(which, t, x, u)`` takes event ``which``: ``on_event`` changes x in place and the discrete
  state inside the system. If it throws (an event iteration that doesn't settle), whatever it throws, it gives
  ``PB_E_FAILED`` and leaves both as they were. An event that resizes the discrete state fails the same way and
  has it put back (``Model::restore_d``), so ``pb_system_discrete`` always writes exactly ``PB_DISCRETE`` values.
  A call giving another number of event functions is ``PB_E_FAILED`` too.
- For DifferentialEquations.jl, ``pb_system_events`` is a ``VectorContinuousCallback``'s condition and
  ``pb_system_event`` its ``affect!``.
- A run makes its own instances from props, so a system's discrete state never reaches one.

**A run** runs on the clock, a major step at a time (``SteppedRun``), and its host paces it:

- ``pb_run_flow(graph, station, variables, settings)`` runs a flow, its inputs being engine blocks.
- ``pb_run_system(system, settings)`` runs one system. Before the first step, ``pb_run_table`` gives an input
  from a table (linear between its rows or held, its end rows held outside them; its rows end the solver's
  steps) and ``pb_run_callback`` gives one from the host's u(t), which isn't guaranteed. An input given neither
  is unwired. The run is the engine's own: the system's linked block fed by internal source blocks, so its
  bits are those of a flow with the same inputs.
- ``pb_run_step(run, y, &t)`` takes the pass at ``t`` and advances the state. For a system run it writes the
  outputs that pass gave into ``y``. It returns ``PB_DONE`` from the last step, whose ``t``, ``y`` and records
  are valid like any other's; a call after it gives ``PB_E_STATE``.
- ``pb_run_records`` hands out the samples since the last call as 32-byte ``pb_record``\ s: node, port, kind,
  components, time, and where the values are (``pb_run_values``, or ``pb_run_text`` for text). Names come
  from ``pb_run_name``, and a vector's components are a JSON list of ids and units.
- Only a run on the clock is supported. A Step flow, a run-once or a station's own executor gives
  ``PB_E_UNSUPPORTED``.

**The Station page** (ABI 2, `paperboat#301 <https://github.com/paperboatlab/paperboat/issues/301>`_) is what
Paperboat's station host serves from a module. The host keeps the protocol (``Session``: the socket, the station and
variables the page set, the batching of samples, run records); the module computes every answer, with the same
code as a station's own process (``core::Page``, ``core/page.hpp``). ABI 1's calls are unchanged. ABI 2 adds imports, so a
host that knows only ABI 1 can't instantiate an ABI 2 module (its linker lacks ``emit``, ``records`` and ``poll``): a
host reads the module's ABI before it instantiates it (``station.wasm.json``'s ``abi``, or the module's imports), and
checks ``pb_abi()`` after.

- ``pb_page_new(psf, run)`` makes a page over the open station, with the flow file it was started with (``--psf``,
  or nothing) and run settings over the station's own (``station.toml``'s ``[run]``, or nothing), and
  ``pb_page_free`` drops it.
- ``pb_page_info`` and ``pb_page_hello`` give what the handshake needs (the engine, domain, run settings and their
  ``mode``, the starter station and variables; the station view, flows, catalog and starter graph).
- ``pb_page_show(station, variables, report)`` gives ``{"messages": [...]}``: the scene, after a ``variables.values``
  when ``report``. ``pb_page_values`` gives the variables' values, ``pb_page_analyse`` an ``analysis.result`` and
  ``pb_page_flow_start`` a flow file's start. A station or variables that don't resolve give
  ``{"error", "kind", "at"}`` (``kind``: ``variables`` or ``station``), a flow file that can't be read ``{"error"}``.
- ``pb_page_run(page, id, graph, station, variables, settings, paced)`` is a whole run in one call, as the
  station's own ``core::run``: Step flows, run-once and a station's executor too. It returns ``PB_OK`` when it is
  done, ``PB_CANCELLED`` when the host stopped it and ``PB_E_FAILED`` when it failed. ``paced`` 0 never paces in
  real time (a headless ``--run``); otherwise the run's settings say, and the module sleeps through WASI's clock.
- As it runs, the module calls the host's imports with the run's handle: ``paperboat_host.emit(run, text,
  size)`` with each message as JSON, ``paperboat_host.records(run, count)`` with each batch of samples (read
  as ``pb_run_records``' are, with ``pb_run_record_data``, ``pb_run_values``, ``pb_run_text`` and
  ``pb_run_name``), and ``paperboat_host.poll(run)`` between steps or frames, which returns non-zero to stop the
  run. During a poll the host gives the run what the page sent: ``pb_page_keys(run, keys)`` (a JSON list of key
  codes held down), ``pb_page_tune(run, variables)`` and ``pb_page_speed(run, speed)``.
- A record whose ``kind`` has ``PB_RECORD_INDEX`` set has a whole index for ``t`` (a run-once Graph by index); the
  host writes it as an integer, as the station's own ``signal`` message does.
- A native host gives the three functions with ``pb_set_page_host``; a module's entry gives its imports.
  A host that calls only systems and stepped runs (JulixBase.jl) still links the three imports, with functions
  that do nothing (``poll`` returning 0): the module imports them whether or not a page runs.

``system_test.cpp`` drives the ABI as a host would. A flow's records and messages are a ``SteppedRun``'s, field
for field; a page's answers and its run's messages and records are those of the station's own page. A system fed a held table gives the bits of a flow with a Number, and ``y`` is ``pb_system_g`` at
each step. It also covers the callback, every refusal, natively and under Wasmtime.

The toolkit plugin ABI
~~~~~~~~~~~~~~~~~~~~~~

A toolkit's host plugin is becoming WebAssembly, so nothing native ships with a toolkit (`simplicial#412
<https://github.com/paperboatlab/simplicial/issues/412>`_). Simplicial 0.4.1 loads, installs and checks such plugins.
The optimization toolkit ships one from 0.2.3 (``optimization.plugin.wasm``); control, opencv and meshop keep their
native plugins. ``<name>.plugin.wasm`` is a WASI reactor. It is built from
the same ``plugin.cpp`` as a native plugin (``PAPERBOAT_TOOLKIT_PLUGIN(register_<name>)``), with the toolkit's code,
against the WebAssembly SDK. It exports ``paperboat/plugin.h`` (``PB_PLUGIN_ABI 1``):

- **The catalog.** ``pb_plugin_catalog`` returns the templates the toolkit registers, as JSON. Every field of their
  ``BlockDef`` is there, plus ``extendable``, ``abstract``, the config, and whether the template makes a block or a
  step and has a check (``plugin_wire::template_json``). A template read back shows and checks as the toolkit's
  own.
- **The instances.** ``pb_plugin_make`` makes a block or a step and returns a handle. Its result says which kind:
  a block, a ``NumericBlock`` or a step. ``pb_plugin_call(handle, op, …)`` runs one of their calls (``PB_OP_*``).
  These are the ``Values`` calls, a ``NumericBlock``'s span calls (its inputs and outputs as flat doubles, its ports
  named once by ``PB_OP_SET_PORTS``) and a step's. ``pb_plugin_check`` runs an extendable template's check, and
  ``pb_plugin_drop`` frees an instance.
- **The wire.** What crosses is one buffer each way, in ``paperboat/toolkit/plugin_wire.hpp``'s format:
  little-endian numbers, text and lists, and values tagged as a number, vector, table or text. A ``Handle`` never
  crosses. A call's ``Context`` crosses as its ``t``, ``dt``, node, ``minor``, the keys down and a stop already asked
  for. A block's logs, progress, metrics, monitor states and ``set_variable`` reach the host through the module's
  ``paperboat_plugin`` imports.
- **What ABI 1 doesn't carry.** It carries no station objects, models, analyses, connectors or handles. A toolkit
  that registers one of those has no plugin module (its catalog says why) and keeps its native plugin.
- **Building it.** ``paperboat_add_toolkit_plugin(<target> NAME <name> SOURCES … [INCLUDE_DIRS …] [LIBRARIES …])``
  (``engine/cmake/StationModule.cmake``, in the SDK) links the toolkit with the ABI's module side
  (``paperboat::toolkit_plugin_module``, ``toolkit/src/plugin_module.cpp``) and the run core's WebAssembly flags, as
  ``<name>.plugin.wasm``. ``SOURCES`` holds the toolkit's ``plugin.cpp``, and ``LIBRARIES`` its static WebAssembly
  library and its dependencies'. A toolkit builds it in Paperboat's build image,
  ``ghcr.io/paperboatlab/paperboat-runtime-wasm-build:0.4.0-dev-r4`` (pin it by digest), whose SDK is Simplicial
  v0.4.0's: ``find_package(Paperboat CONFIG REQUIRED PATHS "${PAPERBOAT_SDK}" NO_DEFAULT_PATH)`` with the toolchain
  ``$WASI_SDK_PREFIX/share/cmake/wasi-sdk-p1.cmake``. The image gives the same bytes on amd64 and arm64, and its CI
  builds a test plugin on both and compares them. simplicial-toolkit-optimization's ``wasm/build.sh`` is a full example.
- **Publishing it.** A release attaches ``<name>.plugin.wasm``, one file for every platform, and the toolkit's
  add-on in its package's index entry pins it as ``plugin = { url, sha256 }`` (`paperboat#483
  <https://github.com/paperboatlab/paperboat/pull/483>`_; the format is in Paperboat's technical manual, :pb:`The package
  manifest <paperboat/technical/packages#the-package-manifest>`). From Paperboat
  0.6.0, ``package install`` fetches and checks it and passes it in ``PAPERBOAT_ADDON_PLUGIN`` (below). A
  ``paperboat`` older than 0.6.0 skips an entry with ``plugin`` with a warning, so keep the previous release's entry
  without it: those users install that one and build its native plugin.
- **Tests.** ``plugin_module_test.cpp`` drives the ABI over the test toolkit (``tests/plugins/abi.cpp``) as a host
  would, natively and under Wasmtime, and compares the answers with the same toolkit's own instances. The
  WebAssembly build also builds ``abitest.plugin.wasm`` and has Wasmtime call its ABI and its catalog.

**Loading them.** ``toolkit::load_plugins`` finds ``<name>.plugin.wasm`` beside the native plugins and loads it
first (``toolkit/src/wasm_plugin.cpp``). It runs on Wasmtime 48.0.11's C API, with the station host's settings:
deterministic, no threads, at most 1 GiB. Each type's template comes from the catalog, and its check and make go to
the module. A block, numeric block or step is a proxy whose calls cross the wire. A station's Python and Julia hosts
give the module the station folder read-only and ``output/`` read-write, at their own paths. A module that fails to
load falls back to a native plugin of the same name, and the load's message says so.

**The scratchpad's folder** (from 0.5.0). The scratchpad's plugins read the folder the page has open, read-only, and nothing else.
Its hello says ``workspace: true``, and the page then sends ``workspace`` (``folder``: the folder, or null on the
Start page) on connect and whenever the folder changes. A run or an analysis makes its blocks inside a
``toolkit::OpenedFolder`` for that folder. A block of a WebAssembly plugin is made in a store of its plugin for that
folder, whose WASI opens only that folder, read-only. Changing the folder makes a new store, and a store lives as long
as a block made in it. A file param is taken relative to the folder. A file param outside it is refused before the
module sees it ("… is outside the folder you opened, <folder> …"), and so is any file param when no folder is open.
WASI keeps a symlink from leading out of the folder. A store that can't read the file is not a reason to fall back to
the native plugin. The CLI's catalog tools and a station's own process make no such scope, and use the store the
plugin was loaded with.

- **Installing one.** ``toolkit install <name> --plugin <file>`` installs a toolkit with its plugin, as
  ``$PAPERBOAT_HOME/toolkits/<name>/lib/<name>.plugin.wasm``. Paperboat passes the plugin it fetched and checked in
  ``PAPERBOAT_ADDON_PLUGIN``, so ``addons.toml`` is unchanged and an older Paperboat still installs. The install
  loads the plugin first (``check_wasm_plugin``) and refuses one that doesn't load, or whose blocks aren't all
  ``<name>/…`` (another toolkit's plugin), before anything is written. It
  builds nothing for that toolkit and asks for no compiler, and it doesn't rebuild a WebAssembly toolkit when one it
  requires changes, because the module carries its own copy. Without a plugin, the toolkit's native plugin is built
  as before, and no older module is left behind. ``toolkit list --json`` says ``"plugin": "wasm"`` or ``"native"``, and so does
  each installed toolkit's ``ToolkitStatus`` in the protocol's ``hello`` and ``toolkits.status``.
- **Compiled once.** A module's machine code is kept in Paperboat's precompile cache, by its rules (Paperboat's
  ``docs/runtime.md``): ``<PAPERBOAT_HOME>/cache/modules/<wasmtime version>/<cpu>/<sha256>.cwasm``, with its header,
  files ``0600`` in folders ``0700``. Later loads read it (``toolkit/src/module_cache.cpp``, a port of Paperboat's).
  paperboat-station and JulixBase share the files, and ``paperboat runtime prune`` removes the unused ones. A file
  that isn't whole, or isn't this module's, Wasmtime's or CPU's, is compiled again and replaced. A cache that can't
  be written only costs the compile (about 0.13 s for optimization's module).
- **The build.** ``-DPAPERBOAT_WASMTIME=<C API dir>`` links Wasmtime (``scripts/wasmtime.sh`` fetches the pinned
  one and prints its folder). CI and the release build set it. Without it, the engine loads native plugins only.
- **The cost.** A call into a module costs about 2.5 µs more than a native one: a flow of 20 numeric blocks takes
  about 60 µs a step rather than 10.
- **Tests.** ``scripts/test_wasm_plugins.sh`` builds ``abitest.plugin.wasm`` and ``paperboat_wasm_plugin_tests``,
  which runs it against the same toolkit compiled in natively. Its hidden ``[.timing]`` case prints the cost per
  call.

The station module
~~~~~~~~~~~~~~~~~~

A station's module, ``station.wasm``, is its own C++ compiled with the run core into one WebAssembly file that
Simplicial's station host and JulixBase.jl both run (`simplicial#256
<https://github.com/paperboatlab/simplicial/issues/256>`_). It is built from the station's folder as it is:

.. code-block:: sh

   scripts/build_station_module.sh <station dir> [<out dir>]   # prints <out dir>/station.wasm

- **What goes in.** The station's ``main.cpp`` and every ``.cpp`` under ``domain/``, unchanged, and every ``.c``
  there, compiled as C (a Modelica external function's C sources, which Articula copies under
  ``domain/externals/``; `#346 <https://github.com/paperboatlab/simplicial/issues/346>`_), with the run core,
  the built-in toolkits, the optional toolkits it links (``STATION_TOOLKITS``, below), and the
  module's entry (``core/src/station_module.cpp``). The station's own ``CMakeLists.txt`` builds its native
  program and isn't read. ``engine/cmake/station_module/`` is the project that builds it, and
  ``paperboat_add_station_module`` (``engine/cmake/StationModule.cmake``) makes a module target in any
  WebAssembly build of the engine.
- **The WebAssembly SDK.** ``scripts/build_wasm_sdk.sh <prefix>`` installs the run core for WebAssembly under
  ``<prefix>``: its static libraries (SUNDIALS included), headers, the module's entry and
  ``lib/cmake/Paperboat``, whose ``find_package(Paperboat)`` defines ``paperboat_add_station_module``, with a copy
  of the ``station_module`` project (``lib/cmake/Paperboat/station_module``) that builds against that SDK. With
  ``PAPERBOAT_SDK=<prefix>``, ``build_station_module.sh`` uses it instead of the engine's sources, with no
  network. Paperboat's build image carries it (`paperboat#300 <https://github.com/paperboatlab/paperboat/issues/300>`_).
  The SDK's place is mapped to ``/paperboat/sdk``, so a module is the same bytes wherever the SDK is installed, and
  the same as one built from the engine's sources. ``PAPERBOAT_BUILD_IMAGE`` (the image's name and version) is what
  ``station.wasm.json`` records as ``build_image``. ``scripts/test_wasm_sdk.sh`` checks it all.
- **Optional toolkits** (`paperboat#392 <https://github.com/paperboatlab/paperboat/issues/392>`_). A station
  that imports ``control``, ``optimization`` or ``opencv`` links it into its module, as a static library: nothing
  is loaded at run time. ``STATION_TOOLKITS`` names them (``control;opencv``), and the module build finds each in
  ``STATION_TOOLKIT_DIRS``, then the SDK's ``toolkits/``, with the toolkits it needs (control brings
  optimization); an entry that isn't a name is a library, linked as it is. The station's ``main.cpp`` registers
  them as a native station does (``control::register_control(r)``), and sees ``PAPERBOAT_HAS_<TOOLKIT>`` (``=1``)
  for each one linked by name, as its native ``CMakeLists.txt`` defines it (example 08 takes its OpenCV path by
  ``PAPERBOAT_HAS_OPENCV``). They are built against an installed SDK, the
  way an installed Simplicial builds a toolkit as a plugin, but static, by ``engine/cmake/toolkit_module/``
  (installed with the SDK):

  .. code-block:: sh

     scripts/build_wasm_deps.sh <prefix> osqp opencv nlopt           # their dependencies, into the SDK
     scripts/build_wasm_toolkits.sh <prefix> <optimization> <control> <opencv>   # each toolkit's engine/toolkit/<name>

  The dependencies are pinned by sha256 and built with the run core's flags: OSQP 1.0.0, NLopt 2.11.0, and OpenCV 4.12.0's
  ``core``, ``imgproc`` and ``imgcodecs``, with PNG and JPEG only. That OpenCV has no threads (``parallel_for``
  runs serially) and no SIMD intrinsics, so its filters are slower than a native build's. libpng and OpenCV's
  codecs use ``setjmp``/``longjmp``, which WebAssembly runs on the same exception handling the module uses
  (``-mllvm -wasm-enable-sjlj``). Ipopt doesn't build for WebAssembly (its linear solvers are Fortran): nonlinear
  problems move to NLopt (SLSQP for constrained ones), whose results are the same bits as a native build's, and
  control's ``nmpc`` to an SQP on OSQP (paperboat#392); Ipopt stays an option natively where it is installed. Each
  toolkit installs as ``<prefix>/toolkits/<name>/``: its library, headers, ``toolkit.toml`` and
  ``paperboat-toolkit.cmake``, which defines ``paperboat::toolkit_<name>`` and gives its version and the hash of
  its sources (its ``CMakeLists.txt``, ``toolkit.toml``, ``include/`` and ``src/``), and its web part,
  ``web-dist/`` (``scripts/bundle_web_part.sh``, the bundle ``toolkit install`` makes; with ``ESBUILD`` or
  ``esbuild`` on ``PATH``). Paperboat's build image carries the three at their releases. ``paperboat module
  build`` puts the web parts of the toolkits a module links in ``$PAPERBOAT_HOME/web-parts/<name>@<version>/``,
  and the page server lists and serves them like an installed toolkit's (an installed one first, else the newest;
  paperboat#452), so the page shows the toolkit's own faces. ``scripts/test_wasm_toolkits.sh`` builds them all and runs the cart-pole's
  and the parts counter's starters from their modules.
- **The entry.** The module is a WASI reactor. A host instantiates it, calls ``_initialize``, then the station
  ABI. At ``pb_open`` the entry runs the station's ``main()`` once. Inside a module, ``paperboat::main`` keeps the
  ``Station`` for the ABI instead of serving. ``load_descriptor_file`` reads the descriptor text the host handed
  in, so the module reads no file.
- **What it exports:** ``memory``, ``_initialize`` and the station ABI, nothing else.
- **What it imports:** ``paperboat_host.input`` (the host's u(t) for a callback input), ``paperboat_host.emit``,
  ``.records`` and ``.poll`` (a page's run, ABI 2) and WASI. A host gives WASI
  with no environment and no arguments, and keeps stderr for the station's own messages. Its files are the
  station's (paperboat-station, paperboat#392): the station's folder read-only as ``/`` and its ``output/``
  read-write as ``/output``, so a file param named relative to the station reads, and a block writing into
  ``output/`` writes; nothing outside the folder opens. The C library still imports WASI's file, clock and random functions, but with nothing given
  they find nothing.
- **Random blocks without a seed.** A Random block whose ``seed`` is 0 draws its seed from WASI's
  ``random_get``. The host draws one seed for the run when it starts, gives every ``random_get`` of that run
  from a generator seeded with it, and writes the seed in the run's record; a run replays bit for bit from its
  seed. Parity fixtures (W5's, the tests') always give their random blocks explicit seeds.
- **The host's engine.** Exceptions on (the new encoding), relaxed SIMD off, threads off, and Wasmtime's NaN
  canonicalisation off (its default).
- **Size.** Debug sections are stripped: the test station's module is about 5 MB.
- **The same bytes wherever it is built.** The build maps every absolute path a module could hold (``__FILE__``
  in SUNDIALS' error macros and in asserts) to fixed names: the engine's sources to ``/paperboat/engine``, the
  build tree and its ``_deps`` to ``/paperboat/build``, the station's folder to ``/paperboat/station`` and
  wasi-sdk to ``/wasi-sdk`` (``-ffile-prefix-map``). So a module's sha256, which a ``.pst`` records, depends only
  on its sources and toolchain.

``scripts/test_station_module.sh`` builds the test station (``engine/tests/module-station``: a linear tank with
feedthrough, also built natively as an ordinary station) as ``station.wasm``. It then drives it from
``engine/tests/module-host``, a native host on Wasmtime's C API (pinned by sha256, ``WITH_C_API=1
scripts/wasm_toolchain.sh``). The host checks, bit for bit:

- a system's names, kind, matrices and start;
- f and g against one correctly rounded operation each;
- the flow run's levels against the same system fed a held table;
- ``y`` against ``pb_system_g`` at every step;
- a callback's input as the host gave it.

It then builds the module again from a copy of the engine and the station in another folder, and checks the two
modules are the same bytes, with no path of the machine in them. CI's ``wasm`` job runs it.

In a .pst
^^^^^^^^^

A ``.pst`` carries the module next to the station's C++ project, which stays its source.
``scripts/package_station.py pack`` (``paperboat pack``) takes ``station.wasm`` from the station's top folder, or
from ``build-wasm/`` where ``paperboat module build`` (and ``scripts/build_station_module.sh``) puts it. It needs the ``station.wasm.json`` the
build wrote beside the module: the ABI it exports (``PB_SYSTEM_ABI``), what built it, the hash of the sources
it was built from, and the module's own ``sha256``. A module without one isn't packed. ``build-wasm/`` and ``station.wasm.json`` aren't packed
themselves; unpacking writes ``station.wasm.json`` back beside the module from ``PACKAGE.json``'s entry (start still
checks the module's bytes against its ``sha256``), so a ``.pst``'s current module starts in the station host as it is,
with no podman or docker (paperboat#301). A station whose folder can't be written (an example a package installed is
read-only on disk) or that is an example keeps its module where its native build goes,
``$PAPERBOAT_HOME/cache/simplicial/examples/<name>-<hash>/build-wasm/`` (``examples::module_dir``): start builds it
there with ``paperboat module build <station> --to <that folder>`` (``package_station.py module --out``) and finds it
there next time, so the example opens and runs where it is installed. ``PACKAGE.json`` gets:

.. code-block:: json

   "module": { "path": "station.wasm", "sha256": "…", "abi": 2, "build_image": "paperboat-runtime-wasm-build:0.4.0-dev-r3",
               "build_digest": "sha256:…", "sources": "…" }

- **Never a stale module.** ``sources`` is the sha256 of one line ``<path> <sha256 of the file>`` per file of
  ``main.cpp`` and everything under ``domain/``, sorted by path, then one line ``toolkit/<name> <version>
  <sources>`` per optional toolkit the module links, sorted by name (a station with none hashes as before).
  Every line is its fields separated by one space and ended by ``\n``; paths are relative to the station's folder,
  with ``/``; hashes are lowercase hex. A toolkit's ``<version>`` is its ``toolkit.toml``'s ``version`` and its
  ``<sources>`` the sha256 of the same kind of lines over its ``CMakeLists.txt``, ``toolkit.toml`` and every file
  under ``include/`` and ``src/``, paths relative to the toolkit's folder, sorted by path. For the cart-pole:

  .. code-block:: text

     domain/cart_pole.cpp 3f1c…\n
     domain/cart_pole.hpp 0d58…\n
     main.cpp 9a07…\n
     toolkit/control 0.3.0 c41e…\n
     toolkit/optimization 0.1.1 7b2d…\n

  ``pack`` gets those toolkits from ``paperboat module toolkits <station> --json``, so a build image that carries
  another version of one makes the module stale; a Paperboat without that command leaves them as
  ``station.wasm.json``'s ``toolkits`` says. The module build writes it each time it runs
  (``engine/cmake/station_module_about.cmake``), and ``pack`` computes it again from the station's folder: a
  module built before a source changed, or a file was added or removed, isn't the one packed. ``test_station_module.sh`` checks the two hashes agree.
- **Never a module changed after its build.** ``station.wasm.json``'s ``sha256`` is the module's as its build wrote
  it; ``pack`` refuses a module whose bytes are no longer those (patched or swapped since), or a
  ``station.wasm.json`` that doesn't give it (a build from before 0.2.0).
- **A C++ station always carries its module** (paperboat#300). For a station whose ``station.toml`` says ``language =
  "cpp"``, ``pack`` builds a missing or stale module first (other sources, changed bytes, a ``station.wasm.json`` that
  doesn't say them, or an ABI older than ``PB_SYSTEM_ABI``, 2: from 0.3.0 ``pack`` takes only ABI 2 modules) with
  ``paperboat module build <station>`` (``$PAPERBOAT_BIN``, else ``paperboat`` on ``PATH``): in Paperboat's build
  image, so the host needs no compiler or CMake, and the same sources give the same bytes on every machine. What the
  build says as it goes (pulling the build image, the first time, with the usual progress, then building) shows as it
  comes, on ``pack``'s stderr. It then checks the new module as above, and packs it; a stale ``station.wasm`` at the
  station's top folder (from an unpacked ``.pst``) never hides the one just built in ``build-wasm/``. With no podman
  or docker the build image can't run, and ``pack`` refuses, naming the cause and the fix (*install podman
  (podman.io), then try again*): it never packs a C++ station without its module. A build image that builds an older
  ABI (Paperboat 0.4.0's builds ABI 1) can't help by building again: ``pack`` says this Paperboat is too old and to
  install 0.5.0 or newer (``MIN_PAPERBOAT``), or, when the running ``paperboatd`` that built it is another version
  than the CLI, to stop it with ``paperboat daemon stop``. A C++ station that runs natively (a toolkit the build image
  lacks) is the exception: it packs with no module, and ``PACKAGE.json``'s
  ``native`` says why. A station that runs an FMU (Articula's FMU path, articula#186) isn't packed:
  ``StationManager::fmu_refusal`` names ``articula export --from-pst``, as its start and ``check`` do. A Python or
  Julia station is packed as before, with a module only if one is there.
- ``format`` stays 0, so older readers ignore the key. A station without a module packs as before, with no key.
- ``build_image`` names the build image and its version (``paperboat-runtime-wasm-build:<version>-r<n>``); a
  module built with ``scripts/build_station_module.sh`` on the host names wasi-sdk and the engine's version.
- ``build_digest`` is the digest of the build image that built the module (``sha256:…``), as ``paperboat module
  build`` writes it in ``station.wasm.json``. **Never a module from another build image** (QA B2): when ``paperboat
  module toolkits <station> --json`` names the image it builds with now (``build_digest``), a module built in another,
  or in one that didn't say (a module built before), is stale and built again, a ``.pst``'s too, so an upgrade's new
  image (its SDK, its toolkits' web parts) reaches every module. When it can't be built (no podman or docker), one
  stale only by its image still runs and packs as it is. A Paperboat that names no digest (0.5.0) decides as before.
- ``unpack`` verifies by default (``--no-verify`` skips it). It refuses a package whose module is missing or isn't the bytes its ``sha256`` names, whatever
  the files list says. ``info`` shows the module.
- From 0.3.0, a ``.pst`` received without a module, or with an older ABI, is built again in the build image when
  it starts, by Paperboat's station host, not here.

The engine benchmark
~~~~~~~~~~~~~~~~~~~~

``engine/bench/`` measures the run core. It is where the engine fast path
(`simplicial#258 <https://github.com/paperboatlab/simplicial/issues/258>`_) is measured: WebAssembly at most
1.5 times native. ``paperboat_bench`` runs four fixtures, each a flow on a station:

- ``pid-position``: QA's MotorMSDLumped, a generated Modelica model, under a PID.
- ``modelica-pid``: QA's MotorMSDPID, a model holding its own PID.
- ``block-chain``: 22 built-in blocks.
- ``discrete``: discrete blocks at several rates.

The bench runs each fixture through ``core::run`` with a record sink, as a host runs a flow headless. For each
fixture and solver it gives the median of seven runs after a warm-up, the time per major step, and an FNV-1a
digest of every record. A NaN is counted as one value in the digest.

.. code-block:: sh

   scripts/bench.sh                    # native and Wasmtime, 60 s of each fixture, and the table
   NATIVE_ONLY=1 scripts/bench.sh --fixture block-chain --solver rk4

The digests make a test, ``bench_identity``, over 3 s of each fixture. A change that should leave the
numbers alone keeps them. A change that alters the numbers on purpose rewrites them with ``paperboat_bench
engine/bench --write <file>`` and says why. The committed digests (``identity.txt``) are WebAssembly's, the same bits
on every platform, and the test runs in the ``wasm-tests`` build, as CI's. Native bits depend on the compiler and the C
library until `simplicial#257 <https://github.com/paperboatlab/simplicial/issues/257>`_ pins them (CI's Linux x86_64
and a developer's differ). So natively a change is checked against the digests of the build before it, with
``--write`` on the base and ``--check`` after. ``engine/bench/README.md``
says where each fixture came from.

The engine fast path
~~~~~~~~~~~~~~~~~~~~

`simplicial#258 <https://github.com/paperboatlab/simplicial/issues/258>`_ makes a step cheaper in small PRs, each
keeping the benchmark's WebAssembly digests. What it has done so far:

- **A step looks nothing up by name.** The run resolves the wiring once when it starts. Each wire keeps where it
  last read its source's value and where that value goes in the block's inputs. A block's outputs are written into
  its outputs in place when it gives the same ports as before. Only when they change (a port added or dropped) does
  every wire look its source up again. A node's sample time (on the clock, or a rate of its own with its last hit)
  is the node's own field, not an entry in a table by its id.
- **Blocks of numbers on arrays.** A ``NumericBlock`` (:doc:`stations`) takes its inputs and gives its outputs as
  arrays of doubles. The run fills a node's input array from its wires and writes its outputs into the node's
  output map in place, so a block further on, a monitor or a Values block reads them as before. Its derivatives and
  zero crossings go straight into the solver's and the event finder's arrays. Converted so far:

  - Gain, Sum, Saturation, Absolute, Deadband, Arithmetic, Hypot, Wrap angle and Map range (its range inputs, when
    wired, over its params: ``NumericStateless::on_ports`` reads which are);
  - every generator (``Generator``, the expression generators Step, Sine, Pulse…, and Clock);
  - the transfer-function family (Transfer function, Zero-pole-gain, Derivative: ``Lti`` and ``Designed``);
  - Integrator and PID;
  - Zero-order hold, Discrete integrator, Rate transition and Relay.

  The rest follow. A block that carries any kind of value (Unit delay) keeps ``Values``. ``Values`` blocks of
  numbers are deprecated and removed at 1.0.
- **Solvers on arrays.** A solver's ``step_into`` keeps its stages in arrays it sizes once, and the run writes its
  derivatives straight into them (``Run::derivatives_into``), so rk4, rk45, rk2, euler and discrete make no vector
  per step. ``step`` with a vector-returning f is the same method with f's vectors copied in and out. cvode and
  ida adapt ``step_into`` to ``step``.
- **A frame makes JSON only for what draws.** The objects', the domain's and the blocks' entities are collected
  first, and the scene patch is built only when there are some. Most flows draw nothing. A block call's guard
  (``Calling``) asks ``std::uncaught_exceptions`` once, not twice: under WebAssembly's exceptions it is slow.
- **Samples hold no strings.** A sample's node and port are views of the run's graph, good while the run lasts,
  and its ``series`` numbers the (node, port) pair from 0, the same for the whole run. A pass copies no name and
  looks up no monitor by name: the run knows a Scope's or a Graph's series by index, a monitor reads its input in
  place, and the output wired into each monitor input is resolved when the run starts. A sink keys what it keeps on
  ``series``: the station ABI looks each series' names up once, not each record's.
- **Progress when it moves.** A frame sends ``run.progress`` when the fraction moved by a thousandth of the run at
  least, and at the end; a run in real time still sends every frame's. A run as fast as it can made thousands of
  them a second, each a JSON message, for a bar no one sees move by less.
- **Event functions once per step end.** A run that watches zero crossings or a Model's events evaluated them at
  each step's start and again at its end, re-evaluating every continuous block for each. The end's values are the
  next start's when nothing they are functions of changed in between: the run keeps the time, the state and each
  function's inputs from the end, and after the next pass takes the kept values when all are the same bit for bit
  (and no param changed and no event came). A Values block's zero crossings, a Values Model's events, a story, a
  domain state or a station object that steps itself always have them evaluated again. Nor does a step that watches
  events evaluate the derivatives at its start any more: only logging between steps uses them.
- **Models of numbers.** A ``NumericModel`` (:doc:`stations`) gives its derivatives, outputs and event functions
  into arrays from x and u as arrays. In a run, u is its linked block's input array and its outputs are written in
  place, as a numeric block's. The station ABI hands it the host's x, u, dx, y and g as they are. ``Values``
  Models are deprecated with ``Values`` blocks. QA's Articula stations in the benchmark are still ``Values``
  Models: they move when Articula's generator does (:doc:`stations`, "What Articula's generator changes").

The run core's tests
~~~~~~~~~~~~~~~~~~~~

``paperboat_core_tests`` holds the test files that need only the run core: solvers, blocks, steps, the
station, events, variables, connections, maths, vectors and lists. Natively, ctest runs them like every
other test. CI also builds them for WebAssembly and runs them under the pinned Wasmtime:

.. code-block:: sh

   PRESET=wasm-tests scripts/build_wasm.sh && scripts/test_wasm.sh

The ``wasm-tests`` preset makes Wasmtime the cross-compiling emulator, with exceptions on and the test data
folder mapped in at its own path. That run is deliberately outside ``scripts/test.sh``'s sandbox: the module
can reach nothing but the test data, while natively ``paperboat_core_tests`` runs in the sandbox with the rest.
``paperboat_tests`` keeps everything that needs the host (the session
and server, records, processes, installers, plugins, hubs), and those tests stay native. This build only
checks that the module passes the tests; it doesn't compare its bits with native ones. That proof belongs to
`simplicial#257 <https://github.com/paperboatlab/simplicial/issues/257>`_.

Results files
-------------

From 0.5.0, ``engine/pbr/`` is ``paperboat::pbr`` (`simplicial#464 <https://github.com/paperboatlab/simplicial/issues/464>`_):
the Paperboat container, ``.pbr``, and its first kind, results, as Paperboat's ``docs/pbr/`` specifies them
(``container.md``, ``results.md``). It is the C++ one of the four libraries (the kit's TypeScript, JulixBase's
Julia, paperboat's Python) held byte for byte to one set of conformance fixtures, and it needs nothing else of the
engine: Articula builds it alone, with ``FetchContent`` at a Simplicial tag and ``SOURCE_SUBDIR engine/pbr``. toml++
reads a manifest, miniz deflates and inflates, and the zip itself is the library's own, so what an entry may be
(stored or deflated, Zip64, no link, the manifest first) is the container's rule, not a zip library's.

.. code-block:: cpp

   #include <paperboat/pbr/results.hpp>
   namespace pbr = paperboat::pbr;

   auto r = pbr::Results::open("runs/motor-step.pbr");   // a zip or its folder; pbr::Refused names why not
   for (const auto& col : r.columns("main")) { /* col.id, col.values: one pbr::Datum a row */ }
   auto speed = r.series("motor.w");                      // speed.t, speed.value

   pbr::ResultsWriter w("run.pbr", manifest);             // .run.pbr.writing/ while it writes
   auto& rows = w.open_table("main", {"t", "motor.w"});
   rows.append({0.0, 1.5});                               // every double in its one spelling
   w.close();                                             // the manifest complete, zipped, renamed in one step

``pbr.hpp`` is the container: ``Container`` reads, ``Writer`` writes the folder form while it runs and zips it at the
end, ``rewrite`` writes a file again keeping every part and key it doesn't know, ``format_double`` and
``parse_double`` are the number spelling, ``Rows`` the CSV dialect read row by row. ``results.hpp`` is the results
kind on it: ``Results``, ``ResultsWriter`` and ``rewrite_results``. A part is read as a stream, never all at once, so
a large run's tables don't have to fit in memory.

``paperboat_pbr_tests`` (``engine/tests/pbr_test.cpp``) reads every ``read/`` fixture to its expected values, each
double compared by its bits, and writes every ``write/`` fixture, comparing each part's bytes and opening the zip
again (and with ``unzip -t``). The fixtures are the copy in ``engine/tests/pbr/``, at the paperboat commit in its
``PIN``; CI checks the copy is that commit's, so a fixture changes only in paperboat.

What the spec left to each library, as this one does it:

- **Paths.** A path is checked as UTF-8 but not for Unicode NFC, and a case clash is found by the default
  lower-case mapping of ASCII, Latin-1, Latin Extended-A, Greek and Cyrillic: the engine carries no Unicode tables.
  A clash in another script is not found.
- **A writer with no origin** is a script: ``app = "script"``, and the compiler in ``engine_version``
  (``"c++ gcc 14.2.0"``), as container.md 2.2 asks a script to name its language.
- **Dates and times** read with an offset are given in UTC with ``Z``, as the other libraries give them; a local one
  stays as written.
- **Numbers** come from ``std::to_chars``' shortest digits and ``std::from_chars``; a libc++ without a
  floating-point ``from_chars`` (Xcode 16) reads with ``strtod_l`` in the C locale, which rounds the same.
- **A zip entry's CRC** is checked when its part is read to its end: a mismatch is an error, as a broken deflate is.

A run's results
~~~~~~~~~~~~~~~

Every run writes its results with this library (`simplicial#465 <https://github.com/paperboatlab/simplicial/issues/465>`_):
``core::RunResults`` (``core/include/paperboat/core/results.hpp``, ``core/src/results_sink.cpp``, in the host) takes
the run's messages and its samples, as a ``Records`` sink, and writes them as they come, the folder form in
``<PAPERBOAT_HOME>/cache/simplicial/runs/<started>-<pid>-<n>-<run>.pbr`` (``.<name>.writing/`` until the run
finishes). A new run removes the oldest past ``kKeptRuns`` (3), a crash's folder too. The session makes one for every
``graph.run``; ``run_starter`` (a headless ``--run``) one for its run, and zips it to ``PAPERBOAT_RESULTS`` when the
CLI's ``--results`` set it (``run <flow.psf> --results <file>``, ``open <flow.psf> --run --results <file>``); a
headless run asked for a file that it couldn't write fails. Such a run does not echo the station's JSON lines (each sample is in the file; from 0.5.1): ``StationManager`` passes on only the run's ``run.finished``, its warnings and errors (an error to stderr), and prints ``results: <file>`` when the run is done, failed or not, if it wrote the file; ``--verbose`` passes every line on, as the station host check (``scripts/station_host_check.py``) needs to compare them with the file.

- **Tables.** A series is a monitor input (``node``, or ``node.port`` for a Scope's), as JulixBase's ``FlowRun``
  names it. The series first sampled at one time make a table (``main``, then ``main2``…), its columns in id order,
  so a guaranteed run saved here and by JulixBase's ``save_results`` give the same table bytes. A row ends when a
  sample of another time, or of a series already in it, comes; a series missing from a row is missing there. A
  vector is a ``shape = [n]`` signal (columns ``id[1]``…), text a ``text`` one; its unit is its components' when
  they share one. Every sample is written as it came, in the container's one spelling of numbers. Tables are flushed
  at most every 100 ms, so a crash loses at most that much.
- **Samples.** The session and ``run_starter`` give the page a ``Records`` sink that writes the samples and sends
  them on as ``signal`` messages, so the file has every double as computed (a ``signal`` message's NaN is ``null``).
  A page that ignores the sink sends ``signal`` messages, and those are read instead.
- **Seeds.** ``Block::seed()`` is the seed a random block draws from, the one given or the one it drew
  (``random_seed`` in ``math/arithmetic_shared.hpp``: from ``std::random_device``, never 0). After ``plan()`` the run
  sends ``run.seeds`` (each block's, in id order), which ``[[seed]]`` keeps as ``<node>.seed``. A story's block made
  again when a path arrives draws again, unreported.
- **What made it.** ``parameters.csv``: the variables (``variable``), every node's ``params`` (``parameter``), the
  station objects' ``props`` (``prop``) and the run's settings (``setting``), with the value the run had (from 0.5.1: a param or prop given by a
  variable or a formula has the value it got, not the reference, and a formula variable has the value the run computed);
  ``[results.solver]``: the settings, the solver's options flattened. ``events.csv``: ``monitor.state`` (kind
  ``monitor``), ``node.state`` running, done and failed (``state``), and the stop. ``log.csv``: ``log`` messages,
  the first 10 000 and the last 1 000. ``[[component]]``: the station's module (the station host's ``--module``,
  else the station's program, ``station_module_path()``, hashed once a process) and each toolkit the station uses,
  an installed one with its plugin's hash. ``[[source]]``: the ``.psf`` (``--psf``), the station's folder by its
  module's hash and its text files (not ``build*`` folders, hidden files or binary ones, 8 MiB in all), paths
  relative to the target's folder, else the flow's hub. ``extensions/simplicial/run.json``: the graph, station,
  variables and settings as given, so a run from the page, which has no file, still says what ran.
- **Guaranteed.** ``results.guaranteed`` is true when a station's module computed the run (a page that never rebuilds:
  Paperboat's station host) and nothing live fed it: no live variables from Julix, no key, no tuning while it ran.
- **The kept bench run.** ``engine/bench/results/pid-position.pbr`` is a guaranteed run of the ``pid-position``
  bench flow (MotorMSDLumped, rk4, 0.5 s) in Paperboat's station host, kept for JulixBase.jl's cross-check. CI's
  station host check (``scripts/station_host_check.py``) writes it again with ``--results`` and fails unless its
  tables hash the same; when a change means they shouldn't, take ``pid-position.pbr`` from the job's
  ``station-host-results`` artifact and commit it. ``results_test.cpp`` reads it with ``paperboat::pbr``, and
  ``web/scripts/results-read.ts`` with the kit's TypeScript reader (CI's Page job).
- ``record.json`` (``--record``) stays as it is, for the Station's replay.

Which server a window is on
---------------------------

A window keeps the server it was opened from
(`simplicial#395 <https://github.com/paperboatlab/simplicial/issues/395>`_). When its session stops, another
session can take the same ports: the app opened again, or another Paperboat home's. Each engine process has an id
that is new each time it starts (``server_id``). A restart keeps it: ``station.restart`` starts the same command
again with the id in ``PAPERBOAT_SERVER_ID``, and the new process takes it out of its environment, so nothing it
starts inherits it. A station the CLI supervises (on Windows it asks the CLI to start it again) gets one id from
the CLI for all of its starts.

- A station says its id in its hello (``server``). The page keeps the first id it hears on the station's address.
  The page sends nothing on a connection until its hello has said it is that station, and when another id answers
  there, the page stops reconnecting and sends nothing more.
- Every HTTP answer, from the page server or a station, carries the id in ``X-Paperboat-Server``. The page sends its
  server's id with each request (the kit's ``serverFetch``). A server whose id is different refuses that request
  with 409, so nothing the page asks reaches the wrong server.

When either server has changed, the window shows the kit's ``ServerGone`` notice: Simplicial stopped, with Reload
and Close window. A station or server that sends no id, an older one, is never treated as a different server.

A station host serving for an older engine sends only what that engine's schema accepts. Simplicial 0.3.0's schema
refuses the hello's ``server``, a toolkit's ``plugin`` and a log's ``msg``, so its ``paperboat check`` would fail the
smoke test of a station in a newer Paperboat's station host. The host reads, from that engine's
``protocol/schema/paperboat-0.schema.json``, the properties of each definition that allows no others, by name (a
message's ``type``, such as ``hello`` or ``log``, and ``ToolkitStatus``), and gives them to ``core::set_schema_keys``
before ``core::main``. Each message after that leaves out every key its type's definition doesn't list, and each entry
of its ``toolkits`` every key ``ToolkitStatus`` doesn't; ``type`` always stays, and a definition not given keeps all
its keys. Given none, every message is sent whole.

The page server's routes
------------------------

``simplicial-engine web start`` serves the page from ``web/dist/`` and answers plain HTTP on the same port as the
WebSocket (``engine/core/src/web/``). Every route is under ``/__paperboat/``. A request must come from this
computer (its ``Host`` and ``Origin``), or it is refused with 403. A ``POST`` that changes something must also carry
the page's own ``X-Paperboat-Page`` header, which a form on another site can't send, or it is refused with 405. Most
routes ask the ``paperboat`` command, so they answer an empty list when Paperboat isn't installed.

.. list-table::
   :header-rows: 1
   :widths: 34 66

   * - Route
     - What it does
   * - ``workspace``
     - ``GET``: the folder or hub the window works in. ``POST {folder}``, ``{hub}``, ``{file}`` or ``{}`` switches it
   * - ``recent``, ``settings``
     - The store every app shares: Recent, and the settings (``POST`` writes through ``paperboat settings set``)
   * - ``hubs``, ``hub/files``, ``hub/file``
     - The hubs (``paperboat hub list``), a hub's or folder's tree with its stations, one ``.psf`` or ``.pss`` to read or
       write, and a screenshot to save in ``screenshots/``. A hub is ``?hub=<id>``, a folder ``?folder=<absolute path>``
   * - ``hub/apps``, ``hub/sessions``, ``hub/open``, ``hub/malachite``
     - Other apps: those installed and running, opening a file in another app, and Open in Malachite
   * - ``station/find``, ``station/start``, ``station/log``, ``station/install``
     - A flow's station: where it is, starting it in the background, its start log, and installing the optional
       toolkits a failed start was missing
   * - ``stations``, ``status``
     - The stations running now, and what each station is doing, starting ones included
   * - ``examples``, ``example/open``, ``example/copy``
     - Paperboat's examples for Simplicial: the list, opening one in place, copying one to a folder
   * - ``package/check``, ``package/install``, ``package/plan``, ``package/make``, ``package/pack``
     - Packages: what a flow needs, installing one in the background (``202 {id}``, then ``GET ?id=``), what an
       install would add, and Make a package from these…
   * - ``subsystems``
     - The block library's Subsystems shelf: the ``.pss`` files packages installed
   * - ``toolkits``, ``toolkits/<name>/index.js``
     - The installed toolkits' web parts, which the page loads before its first draw, and their files
   * - ``launcher``
     - Opens Paperboat's Launcher on its Runtimes or Packages page
   * - ``variables.remote``, ``share``
     - Live variables from Julix: the merged list, and the WebSocket Julix sends them on

Help ids and messages
---------------------

Every panel, page and dialog of the page has a help id, and every message the user can see has an id with what it
means and what to do. Both are declared in the page and checked by CI:

- ``web/src/docs.ts`` names every panel, page and dialog. F1 opens the docs page of the one around the focus, else
  Simplicial's docs. The docs version in that address is the release's when the commit is its tag, else ``next``.
- ``web/src/messages.ts`` is the message catalogue: every toast the page shows and every error the engine sends.
- ``npm run docs:export`` writes the keys, the Ctrl K commands, the settings, the messages and the help ids to
  ``docs/export/``, where the docs build reads them, and the engine's messages to
  ``engine/core/include/paperboat/core/said.hpp``. The engine fills one in with ``say("simplicial.msg.<id>")``, and an
  HTTP refusal carries its id in ``X-Paperboat-Msg`` so the page's toast can link to it. CI fails when either output
  is stale.

The behaviour behind them (F1, toasts, the message format) is the UI kit's, ``@paperboatlab/ui``.

The toolkits' docs
------------------

From 0.5.0 the toolkits' docs are a Malachite hub made from their catalogs
(`malachite#358 <https://github.com/paperboatlab/malachite/issues/358>`_), so a block's page never drifts from its
descriptor:

.. code-block:: console

   $ npm run docs:toolkits -- <out> --engine engine/build/tools/paperboat-catalog [<package>...]
   10 toolkits, 115 blocks, to <out>
   $ malachite hub site <out> <site> --check

Each package's catalog is what ``paperboat-catalog`` prints for a descriptor importing it (or a file, ``--catalog
<package>=<file.json>``); with no package named, every package of ``engine/toolkit/src`` (``--src``). The hub has a
note per block, ``<package>/blocks/<type>.md``, at the Sphinx site's paths: its description, its ports and its
params from the catalog, the prose in its folder's ``doc.rst`` (or ``doc.md``; a block with no folder of its own, ``docs/blocks/<type>.rst``), and the block drawn by the kit's ``flowPreviewSvg`` on
a one-block flow with the catalog's ports, as ``<type>-light.svg`` and ``<type>-dark.svg``, which the reader shows as
one picture in its theme. A package's ``docs/index.rst`` (or ``.md``) is its page when it has one; the reStructuredText the toolkits keep for Sphinx is converted to Markdown for the hub (from 0.5.1: the package's page keeps all its prose, as the Sphinx site has it), and a construct the converter lacks fails the command. It fails, writing nothing, when
a drawing's ports aren't its catalog's. CI's engine job makes it from every built-in package and checks its export;
``web/test/toolkitDocs.test.ts`` keeps a fixture toolkit's hub (``web/test/fixtures/toolkit``).

Working on the code
-------------------

- From 0.5.0 the engine's help, usage lines and messages name ``simplicial`` (``simplicial new``, ``simplicial start <station>``),
  not ``paperboat``: ``paperboat`` is the platform's CLI and runs only the commands ``commands.toml`` lists, while
  ``simplicial <command>`` reaches every one.
  From 0.5.1 so do ``--version``, the scratchpad's start line and the web app's.
- ``ARCHITECTURE.md`` maps the code: what each folder holds, how data moves, and where to make common changes.
  ``scripts/README.md`` lists every script and what CI runs.
- From 0.4.1 the repository is formatted and linted with Biome (TypeScript, JavaScript, CSS and JSON) and
  clang-format (C++). ``npm run check`` runs the formatters' check, the linter and the type check, as CI's ``checks``
  job does; ``npm run format`` rewrites what it complains about.
- Before a release publishes, the parity fixtures' modules are run in ``paperboat-station`` on Linux and macOS,
  x86_64 and arm64, and must give the same bits on every platform (``parity.yml``,
  `simplicial#257 <https://github.com/paperboatlab/simplicial/issues/257>`_).
- ``engine/tests/release_toolkits_test.sh`` checks toolkit stations on a release install, in CI: the cart-pole
  example starts from its module in Paperboat's station host with the build image's toolkits and runs its starter,
  and, when the image lacks a toolkit, the wait screen's Install builds it as a plugin and the station starts.
