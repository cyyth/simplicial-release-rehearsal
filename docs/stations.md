# Writing a station

A station is a `descriptor.toml` and its domain code. The engine loads it, and the page gets everything it shows (blocks, station objects, the starter graph, the scene) from the engine.

## C++ stations

> [!note]
> Not written yet: `StationObject`, the descriptor, building against the engine.

**Which engine a C++ station builds against.** Its `CMakeLists.txt` asks for an installed SDK with `find_package(Paperboat 0.1 CONFIG REQUIRED)` (`paperboat new --cpp` and Articula's exports write that line). Any newer 0.x SDK satisfies it, since the engine's C++ API only adds within 0.x: a station written for 0.1 builds against 0.2 unchanged. 1.0 will refuse it, and an SDK older than the one a station asks for refuses it too.

**Packing a C++ station.** From Simplicial 0.3.0, `paperboat pack` builds a C++ station's module, `station.wasm`, itself when it is missing or stale (a station whose `station.toml` says `language = "cpp"` and that has a `main.cpp`). Stale is: built from other sources than `main.cpp` and `domain/` now, bytes changed since its build, a `station.wasm.json` that doesn't give them, or a module built for station ABI 1: `pack` takes only ABI 2 modules, and builds an older one again. `pack` runs `paperboat module build <station>` (`$PAPERBOAT_BIN`, else `paperboat` on `PATH`), which builds the module in Paperboat's build image, so the host needs podman or docker but no CMake or compiler. It then checks the new module as it checks any, and packs it into the `.pst`. With no podman or docker it refuses and writes no `.pst`: *pack builds a C++ station's module first, and it didn't build: a station's module is built in Paperboat's build image, which needs podman or docker, and neither is here: install podman (podman.io), then try again*. With no `paperboat` to run it says *install Paperboat, then pack again*. Paperboat 0.5.0 is the oldest whose `module build` this `pack` takes: 0.3.1's refuses, and 0.4.0's build image builds for ABI 1, so `pack` refuses and says *this Paperboat is too old for this Simplicial. Install a newer Paperboat (0.5.0 or newer, whose build image builds ABI 2), then try again*. When an upgrade left an older `paperboatd` running, which builds with its own image, it says so instead, with how to stop it (`paperboat daemon stop`; the new one starts when needed). Simplicial 0.2.0's `pack` builds no module: it packs a station without one as it is, and refuses a stale one, saying to rebuild it with `scripts/build_station_module.sh`. A Python or Julia station packs as before. A C++ station that runs natively, for the same reasons its start does (below: a toolkit the build image doesn't carry), packs with no module and builds none: `PACKAGE.json` says why (`native`), and `pack` prints it (*no module: …*).

**Starting a C++ station.** From Simplicial 0.3.0, `paperboat run` and `open` (and `check`) run a C++ station in Paperboat's station host, `paperboat-station`, from its module: every number is computed in WebAssembly, the same on every machine, and nothing is compiled on the host. A station whose module is current (as `pack` judges it, and built for station ABI 2) starts as it is, with no podman or docker; so does a `.pst`, which carries its module. A missing or stale one, or one built for ABI 1 before 0.3.0, is built once with `paperboat module build` first, which needs podman or docker and says so without them. The host is `$PAPERBOAT_STATION`, else `paperboat-station` on `PATH`, else the one beside `paperboat`; Paperboat's packages install it, from Paperboat 0.5.0, the oldest this Simplicial runs C++ stations with. Without it a C++ station doesn't start: with an older Paperboat (0.4.0 has no station host) it says *Paperboat 0.4.0 is too old for this Simplicial … install Paperboat 0.5.0 or newer*, and with none, to install Paperboat. A module built for it by an older `paperboatd` that an upgrade left running is refused as `pack` refuses it, with how to stop that daemon. The engine's own scratchpad (a checkout's) still builds and runs natively.

A station that needs an optional toolkit (control, optimization, opencv) gets it linked into its module from Paperboat's build image (paperboat#392), and starts from its module like any other: nothing needs installing here. `paperboat module toolkits <station> --json` says which toolkits the image carries; while it lacks one the station needs, or this Paperboat can't say (0.4.0 has no such command, and its image links none), or no Paperboat is installed, the station builds with CMake and a C++ compiler and starts natively, as before, with that toolkit installed. A station names its toolkits in `station.toml` (`toolkits = ["control"]` under `[station]`), in `toolkit_requirements.toml` or by its descriptor's imports; Simplicial and `paperboat module toolkits` read all three the same way, and `paperboat module build` refuses a name it doesn't know, listing those it does. `check` and `pack` take the toolkits from the build image too: neither needs them installed unless the station runs natively. The start says why, the station's hello carries it (`native`), and the page's run notch shows a *native* chip with the reason, naming the toolkit, in full under ⋯.

A station that runs an FMU, from Articula's FMU path (an `fmu/<name>.fmu`, or sources that load it from `PAPERBOAT_FMU_DIR`), doesn't start, check or pack: a station runs from its WebAssembly module, and an FMU is native code, which a module can't load. The FMU path is gone (articula#186), and Simplicial 0.3.0's native start for such a station with it. The refusal names the command that exports it again on the equations path, from the `.pst` it came from:

```
It runs an FMU (fmu/MotorViz.fmu), which Simplicial doesn't run: a station runs from its WebAssembly module, and
an FMU is native code. Export it again on the equations path, with Articula 0.4.0 or newer:
articula export --from-pst /home/me/stations/MotorViz.pst
```

`articula export --from-pst` reads the model from the package and writes the new `.pst` in its place, keeping the old one beside it. A `native = "<why>"` line in a `station.toml` (Articula 0.2.0 and 0.3.0 wrote it on that path) is read no more.

**A station's numbers change once in 0.3.0.** A C++ station's runs now come from its module, built with wasi-libc's maths and without floating-point contraction, where they came from the host's compiler and C library: the last bits of a run's samples can differ from 0.2.0's, once, and are then the same on every machine.

**A station module built before 0.2.0.** A station's module records its own sha256 in `station.wasm.json` when it is built, and `pack` refuses a module whose bytes are no longer those. A module built before 0.2.0 has no sha256. From 0.3.0, `pack` builds such a module again itself, as above. [Technical Manual](technical_manual.md) has what a module holds.

### A block of numbers

A block whose ports are all numbers derives from `paperboat::NumericBlock`. Its inputs and outputs are arrays of doubles in its ports' order. An unwired input reads 0, and `ports.wired(i)` says whether input `i` is wired. The engine calls these forms directly, with no map made per call ([simplicial#258](https://github.com/paperboatlab/simplicial/issues/258)):

```cpp
struct Scale final : paperboat::NumericBlock {
  explicit Scale(const paperboat::Values& params) : gain(paperboat::get_or(params, "gain")) {}
  void step_into(const paperboat::Context&, paperboat::Ports ports) override { ports.out[0] = gain * ports.in[0]; }
  double gain;
};
```

Each form of `Block` has a numeric one:

| `Block` (Values) | `NumericBlock` |
| --- | --- |
| `step(ctx, in) -> outputs` | `step_into(ctx, ports)`: `ports.in` to `ports.out` |
| `outputs()` (no feedthrough) | `outputs_into(out)` |
| `outputs_for(ctx, in)` | `outputs_for_into(ctx, ports)`, false if it can't |
| `derivatives(ctx, in)` | `derivatives_into(ctx, in, dx)` |
| `zero_crossings(ctx, in)` | `zero_crossing_count()` and `zero_crossings_into(ctx, in, g)` |

The rest (`states`, `state`, `set_state`, `feedthrough`, `stateless`, `set_param`, `next_breakpoint`, `linearize`, `entities`) is the same for both. `NumericBlock`'s Values forms are adapters to the numeric ones. An analysis, a block run element by element on a vector, or a Step flow call them, by the port ids the engine gives the block.

**Values blocks are deprecated** (the owner's decision, 2026-12-06): a block of numbers on `Values` is removed at 1.0. Until then the engine runs it as before, and `define_block` prints a compile-time deprecation warning naming it, at the station's line that names `define_block<B>`, whether the station builds in the tree or against the installed SDK. A block with vector, table, text or handle ports keeps `Values`. It declares `static constexpr bool values_ports = true;` and the warning goes away.

To move a block to numbers:

1. Derive from `paperboat::NumericBlock` instead of `paperboat::Block`.
2. Replace `step` with `step_into`. `get_or(in, "u")` becomes `ports.in[i]`, where `i` is `u`'s place in the block's inputs. `in.contains("u")` becomes `ports.wired(i)`. Write each output into `ports.out[j]`, in the block's outputs' order.
3. Do the same for whichever of `outputs`, `outputs_for`, `derivatives` and `zero_crossings` it has, with the table above.
4. Change nothing else. The results are the same bits.

### A Model of numbers

A station object that is a dynamical system derives from `paperboat::NumericModel` (`model.hpp`). Its state x is an array in `states()`' order, u its linked block's inputs in their ports' order (an unwired one reads 0), and y its outputs in theirs. The engine and the station ABI call these forms directly, with no map made per call ([simplicial#258](https://github.com/paperboatlab/simplicial/issues/258)):

```cpp
struct Tank final : paperboat::NumericModel {
  explicit Tank(const paperboat::Values& p) : NumericModel({paperboat::get_or(p, "x0")}), tau(paperboat::get_or(p, "tau", 1)) {}
  void derivatives_into(double, std::span<const double> x, std::span<const double> u, std::span<double> dx) const override {
    dx[0] = (u[0] - x[0]) / tau;
  }
  void outputs_into(double, std::span<const double> x, std::span<const double>, std::span<double> y) const override {
    y[0] = x[0];
  }
  std::vector<paperboat::Entity> entities(const std::string&, double) const override { return {}; }
  double tau;
};
```

Each of `Model`'s Values forms has a numeric one:

| `Model` (Values) | `NumericModel` |
| --- | --- |
| `derivatives(t, x, in) -> dx` | `derivatives_into(t, x, u, dx)` |
| `outputs(t, x, in) -> outputs` | `outputs_into(t, x, u, y)`: y is zeros on entry |
| `events(t, x, in) -> g` | `event_count()` and `events_into(t, x, u, g)` |
| `on_event(which, t, x, in)` | `take_event(which, t, x, u)`: x changed in place |
| `read()` | none: the adapter gives `outputs_into` at its last step |

Without feedthrough, `outputs_into` gets u as zeros, as `outputs` gets no inputs. The rest (`feedthrough`, `states`, `linear`, `d()` and `discrete()`, `discrete_states`, the solver and `entities`) is the same for both. `NumericModel`'s Values forms are adapters to the numeric ones, by the port ids its linked block has: `define_object` and the engine set them (`set_ports`).

**Values Models are deprecated** with Values blocks (the owner's decision, 2026-12-06), and removed at 1.0. Until then the engine runs them as before, and `define_object` prints a compile-time deprecation warning naming one, at the station's line, as `define_block` does.

To move a Model to numbers:

1. Derive from `paperboat::NumericModel` instead of `paperboat::Model`.
2. Replace `derivatives` with `derivatives_into`. `get_or(in, "u")` becomes `u[i]`, where `i` is `u`'s place in the linked block's inputs. Write each derivative into `dx[k]`.
3. Replace `outputs` with `outputs_into`, writing each output into `y[j]` in the linked block's outputs' order. Drop `read()`: a NumericModel's is its outputs. A Model that has only `read()` moves it into `outputs_into`.
4. With events, replace `events` with `event_count` and `events_into`, and `on_event` with `take_event`.
5. Drop a `step` override that only held the inputs for `read()`: the adapter holds them.
6. Change nothing else. The results are the same bits.

### What Articula's generator changes

A station Articula generates from a Modelica model (`articula generate`, ODE and linear paths) moves as above:

- The generated class derives from `paperboat::NumericModel`.
- `eval(t, x, in)` takes `std::span<const double> x` and `std::span<const double> u`. Its inputs are read as `v.u = u[0]`, in the linked block's inputs' order (the `.inputs` it writes in `register_…`), not with `get_or`.
- `derivatives` becomes `derivatives_into(t, x, u, dx)`, writing `dx[k] = v.der_…` in the states' order.
- `outputs` becomes `outputs_into(t, x, u, y)`, writing `y[j] = v.…` in the linked block's outputs' order. `read()`, the `step` override, and the members it holds the inputs in (`in_`, `t_`) go.
- A hybrid model's `events` becomes `event_count()` (the number of its zero-crossing functions) and `events_into`, and `on_event` becomes `take_event`, with x as a span changed in place. Its discrete state stays `discrete()` and `d()`.
- `feedthrough`, `states`, `linear`, `discrete_states`, the props, `Params` and `register_…` stay as they are.

The station ABI is unchanged: it already passes flat arrays, and now hands them to a NumericModel as they are.

## Python and Julia stations

The engine is always the station: it loads the descriptor, checks and runs the graph, integrates the models and serves the page. A Python or Julia station adds only its domain code, one file that runs in a Paperboat runtime (`python@3.12` or `julia@1.11`) which `paperboatd` starts for it: in a container (podman, then docker; no network, a read-only root), or as a process on the host when there is no container backend. The engine calls the code over `paperboat-runtime/0`; nothing of Python or Julia is loaded into it.

```sh
paperboat new demo --python     # or --julia: station.toml, descriptor.toml, station.py, expected.json
paperboat run demo              # serve it on ws://localhost:51312 and open it in Simplicial
paperboat check demo            # manifest, catalog, protocol smoke test, golden run
```

The first start pulls the runtime's image, which takes a while; later starts take a second or two.

### The files

- **`station.toml`**: `language = "python"` or `"julia"`, and `run`: the domain file (`station.py`, `station.jl`), relative to the station's folder. `[run]` sets what a C++ station sets in code: the run's `duration` and `dt`, `mode` (`"clock"`, or `"once"`: the Flow evaluated once), `emit_every` (signals and the scene every N steps), `speed` (times real time) and the `solver`; `[view]` is the scene's camera hint (`mode = "2d"`, `center`, `height`; or `mode = "3d"` and a `camera`).
- **`descriptor.toml`**: As for any station: the packages it imports, its starter graph and station. Its `domain` is the package the file's types join, so the palette has them without listing them.
- **`station.py` / `station.jl`**: Classes (Python) or structs (Julia), each registered with a name and a definition. The name is the type the descriptor and the flow use.

```python
import paperboat_runtime as pb

class Scale:
    def __init__(self, gain=2.0):          # the params, as keywords
        self.gain = gain

    def step(self, ctx, inputs):           # once per pass of the clock
        pb.log(f"t = {ctx['t']}")           # a Console line
        return {"y": self.gain * inputs.get("u", 0.0)}

pb.register("scale", Scale, definition={
    "label": "Scale", "inputs": ["u"], "outputs": ["y"], "params": {"gain": 2.0},
})
```

```julia
struct Scale
    gain::Float64
end
Scale(; gain = 2.0) = Scale(gain)
step(b::Scale, ctx, inputs) = Dict("y" => b.gain * get(inputs, "u", 0.0))

PaperboatRuntime.register("scale", Scale; definition = Dict(
    "label" => "Scale", "inputs" => ["u"], "outputs" => ["y"], "params" => [("gain", 2.0)]))
```

A Julia `Dict` has no order: give params (and props) as a list of `(id, default)` pairs to keep the order the card shows. Python keeps a dict's order.

### The definition

- **`base`**: What the type is: `"block"` (the default), `"step"` (a block on a Step flow's path), `"object"` (a station object) or `"model"` (a station object the engine's solver integrates).
- **`label`, `description`**: What the palette and the card show.
- **`kind`**: A block's `"function"` (the default), `"source"`, `"probe"` or `"monitor"` (with `instrument`, the Board face that shows it: `"graph"`, `"display"` …). An optional toolkit's face (opencv's `"image"`) comes with the toolkit: `simplicial toolkit install` bundles its web part, and the page loads it at start, before the Board draws. A station whose module links the toolkit from Paperboat's build image has its web part too: `paperboat module build` puts it in the paperboat home, and the page loads the parts placed since it opened when the station says hello (its module built) or a toolkit is installed, so the face shows without a reload. A face the page doesn't have shows the monitor's value as text, and a picture, an image's `data:image/…` URL such as the opencv `view` block sends, as a picture; the Board names the toolkit whose face it is, with Load again and Install when the toolkit isn't installed here (Install compiles it on this computer; a web part that failed to load is named in the browser's console).

  A toolkit's web part (`web/index.tsx` beside a block) exports `register(host)`. Its bundle keeps React and `@paperboatlab/ui` external, and the page gives it its own copies of `react`, `react/jsx-runtime`, `react-dom`, `react-dom/client`, `@paperboatlab/ui` and its `/plot`, `/scope` and `/stage`; a part that imports any other module of the kit doesn't load.
- **`inputs`, `outputs`**: Ports: a name (`"u"`), or `{"id", "type", "unit", "dimension", "components"}`.
- **`params` (a block), `props` (an object)**: `{"id": default}`, `[("id", default)]` or `[{"id", "default", "type", "options", "unit"}]`. The default says the type: a number, `true`/`false` (a checkbox), text; `type` names the others (`"enum"` with `options`, `"key"`, `"file"`, `"variable"`).
- **`feedthrough`, `elementwise`, `flows`**: As for a C++ block. A block with `"feedthrough": false` answers `current()` with its outputs from its state alone, and takes its inputs in `step` after the pass.
- **`interactive`**: `true` for a block someone works or watches as it runs (a gamepad, a camera, a serial port): a run as fast as it can is over before they could, so a flow with one runs live, in real time.
- **`links`, `role`, `block` (an object)**: The slots other objects fill, `"body"` or `"joint"`, and its linked block (`{"inputs", "outputs", "kind"}`, a probe by default), which has the object's id on the Flow.
- **`solver` (a model)**: Its solver when its `solver` prop doesn't say: `"auto"` (the run's), `"rk4"` …

### What the engine calls

Python calls `instance.method(*args)`; Julia `method(instance, args...)`, a function of the station file. Optional methods may be left out: the engine remembers that a type lacks one.

| base | required | optional |
| --- | --- | --- |
| block | `step(ctx, inputs) -> outputs` | `current() -> outputs`, `entities()` |
| step | `tick(ctx, inputs) -> port` | `enter(ctx, inputs)`, `outputs()`, `may_start()`, `ends_run()`, `restarts()`, `shared()` |
| object | – | `read() -> outputs`, `step(ctx, inputs)`, `entities(id, z)`, `link(slot)` |
| model | `initial() -> x`, `derivatives(t, x, inputs) -> dx` | `read(x) -> outputs`, `entities(id, z, x)` |

`ctx` is `{"t", "dt", "id", "keys"?}`: the run clock, the step, the block's id on the Flow and the keys held down. Inputs and outputs are `{port: value}`: numbers, lists of numbers, tables (lists of rows) or text; an unwired input is absent. `port` is the step output to leave by (`""` stays). `entities` returns the shapes to draw, `[{"id", "shape", "pos", "size", "rot", "color", …}]` (ids prefixed with the object's `id`, at depth `z`). A model's state lives in the engine's solver, so `read` and `entities` get it as `x`.

`log(text, level)` (Python `paperboat_runtime.log`, Julia `PaperboatRuntime.log(text; level)`) writes a Console line while the engine waits for the call; `print` goes to the runtime's own log (`paperboat runtime logs <instance>`). An error in the code fails the run with its message and the block's id, and its traceback goes to the station's output; the station keeps going. Opaque handles (images, meshes) don't travel to a runtime.

### Packages and lifetime

A station's packages are yours, in every folder: Paperboat installs them once in the runtime's user volume, never in the image or on the host: `paperboat package add python numpy` (`julia` likewise); `paperboat deps install` says so. A Python station file imports the station's other modules (its folder is on `sys.path`); a Julia one `include`s them.

The runtime starts with the station and ends with it: stopping the station (or {kbd}`Ctrl C`) ends the runtime and its container goes, so the next start loads edited code fresh. A station that is killed leaves its runtime idle, and `paperboatd` removes it after its idle timeout. A runtime that crashes fails the run in progress; the next run starts it again. Every call crosses a socket (tens of microseconds), so a model's `derivatives` is the expensive part; the shared-memory fast path and coarser calls ([paperboat#438](https://github.com/paperboatlab/paperboat/issues/438)) come later.

## Running one headless

`<station> --run` runs the starter once, as fast as it can, and prints every protocol message as one JSON line on stdout; it exits 0 when the run is done and 1 when it failed. `--duration S`, `--psf name.psf` and `--var name=value` change what it runs. Only the protocol reaches stdout: the engine writes it to a copy of stdout taken as the process starts and points stdout at stderr, so whatever the station's code or a library prints (an FMU's runtime writes its log to stdout) goes to stderr, line by line, and every stdout line parses. That holds from before the station's `main()`: its first lines and its static constructors' print to stderr too. Only what a shared library prints as it loads, before the engine's own start, can still reach stdout; on macOS and Windows a static constructor in the station's program that runs before the engine's can too, as they run in link order. The copy isn't inherited: a program the station starts and leaves running doesn't hold the output open, so a reader sees its end when the station ends. On Windows the process's standard output handle is pointed at stderr too (for code on another C runtime), and the lines end in `\n` as everywhere.

## Toolkits

> [!note]
> Not written yet: the built-in toolkit and the optional `simplicial-toolkit-*` packages.
