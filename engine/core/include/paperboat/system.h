/* paperboat/system.h: the station ABI (simplicial#256), version PB_SYSTEM_ABI.
 *
 * What a station module (station.wasm) exports, so a host (Simplicial's station host, JulixBase.jl) can run a
 * station's systems and flows. Plain C: integers, doubles and pointers into the module's memory. The run core
 * implements it (engine/core/src/system.cpp); a native build has it too, for tests and native hosts.
 *
 * Conventions:
 * - Functions that make something return its handle (> 0), or a status < 0. The others return PB_OK (0), PB_DONE
 *   (pb_run_step: that was the run's last step, whose t and y are written) or a status < 0. After a status < 0,
 *   pb_error() says what went wrong.
 * - Text goes in as UTF-8 (a pointer and a length) and comes out NUL-terminated, owned by the module: valid until the
 *   next call that changes what it names.
 * - JSON goes in only: a station object's props, a flow, its station and variables, a run's settings, in the
 *   shapes a .psf and graph.run use. Samples come out as flat records (pb_record), never as JSON.
 * - The host writes into the module's memory with pb_alloc and frees it with pb_free.
 * - Nothing is written to stdout. A run's logs and other messages are read with pb_run_messages.
 * - One thread. Handles are the module's own; any number may be open at once.
 * - Numbers cross as flat arrays of doubles in a fixed order (states, inputs, outputs, parameters as
 *   pb_system_name lists them), never as maps: what is behind them may change without a new ABI.
 * - A NaN is one value. Every double that comes out (a record's values, f, g, y, matrices) may be NaN, and under
 *   WebAssembly a NaN's sign and payload bits differ by CPU. A host canonicalises NaNs, or compares two doubles
 *   as equal when both are NaN, and never compares a NaN's bits.
 *
 * In WebAssembly (station.wasm, wasm32), the module exports these functions under their names. Every pointer and
 * size_t is an i32: an offset into the module's exported memory, little-endian. int32_t and uint32_t are i32,
 * double is f64, void returns nothing. For example pb_run_step is (i32 run, i32 y, i32 t) -> i32 and pb_system_f
 * is (i32 system, f64 t, i32 x, i32 u, i32 dx) -> i32. The only struct that crosses is pb_record (below, 32 bytes,
 * 8-aligned): node at offset 0, port 4, kind 8, components 12 (u32 each), t 16 (f64), first 24, count 28 (u32).
 * The module imports paperboat_host.input: (i32 run, i32 input, f64 t) -> f64 (pb_host_input_fn, below), and from
 * ABI 2 paperboat_host.emit: (i32 run, i32 text, i32 size), paperboat_host.records: (i32 run, i32 count) and
 * paperboat_host.poll: (i32 run) -> i32 (the Station page's run, below). A host that never runs a page gives them all
 * the same (emit and records doing nothing, poll returning 0).
 *
 * ABI 2 (paperboat#301) adds the Station page (pb_page_*) and PB_RECORD_INDEX; ABI 1's calls are unchanged. It adds
 * imports too, so a host that knows only ABI 1 can't instantiate an ABI 2 module: its linker lacks
 * paperboat_host.emit, .records and .poll. A host reads the module's ABI before it instantiates it (station.wasm.json's
 * "abi", or the module's imports), and checks pb_abi() after.
 * ABI 3 adds pb_run_data with no new imports. ABI 2 hosts can still run flows needing no series data.
 */
#ifndef PAPERBOAT_SYSTEM_H
#define PAPERBOAT_SYSTEM_H

#include <stddef.h>
#include <stdint.h>

#define PB_SYSTEM_ABI 3

#if defined(__wasm__)
#define PB_API(name) __attribute__((export_name(#name)))
#elif defined(_WIN32)
#define PB_API(name) __declspec(dllexport)
#else
#define PB_API(name) __attribute__((visibility("default")))
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* Statuses. */
#define PB_OK 0
#define PB_DONE 1              /* pb_run_step: that was the run's last step */
#define PB_E_ARGUMENT (-1)     /* a value that doesn't fit: bad JSON, an index out of range, a null pointer */
#define PB_E_STATE (-2)        /* not open yet, opened twice, or a run that has finished */
#define PB_E_NOT_FOUND (-3)    /* no such handle, type or port */
#define PB_E_FAILED (-4) /* the station's code threw, or a run failed: pb_error() and the run's messages say why */
#define PB_E_UNSUPPORTED (-5) /* pb_run_*: on the clock only, not a Step flow, a run-once or a station's own executor */
#define PB_CANCELLED 2 /* pb_page_run: the host stopped the run (paperboat_host.poll) */

/* What pb_system_count and pb_system_name list. */
#define PB_STATES 0
#define PB_INPUTS 1
#define PB_OUTPUTS 2
#define PB_PARAMETERS 3
#define PB_DISCRETE 4 /* pb_system_count, _name, _unit: its discrete states (Model::discrete_states) */
#define PB_EVENTS 5 /* pb_system_count only: its event functions (the size of Model::events, fixed) */

/* pb_system_kind. */
#define PB_KIND_ODE 0 /* dx/dt = f(t, x, u), y = g(t, x, u) */
#define PB_KIND_LINEAR 1 /* and exactly x' = A x + B u, y = C x + D u (pb_system_matrices); never one with events */

/* How a table input reads between its rows (before the first and after the last it holds the end row). */
#define PB_TABLE_LINEAR 0
#define PB_TABLE_HOLD 1

/* What a record's values are. */
#define PB_RECORD_NUMBER 0 /* values[first], count 1 */
#define PB_RECORD_VECTOR 1 /* values[first .. first + count) */
#define PB_RECORD_TEXT 2 /* text[first .. first + count): UTF-8, not NUL-terminated */
#define PB_RECORD_INDEX 0x100u /* or'ed into kind (ABI 2): t is a whole index, not a time (a run-once Graph by index) */

#define PB_NONE UINT32_MAX

/* One sample of a monitor, as a flat record: 32 bytes, the same layout in the module and on the host. */
typedef struct pb_record {
  uint32_t node; /* names: the monitor's id */
  uint32_t port; /* names: the input it came in by ("" when the monitor has one) */
  uint32_t kind; /* PB_RECORD_* */
  uint32_t components; /* names: a vector's components as a JSON list of {"id", "unit"}, or PB_NONE */
  double t; /* the run clock, s */
  uint32_t first;
  uint32_t count;
} pb_record;

/* The module. */
PB_API(pb_abi) uint32_t pb_abi(void);                     /* PB_SYSTEM_ABI */
PB_API(pb_alloc) void* pb_alloc(size_t size);             /* null when out of memory */
PB_API(pb_free) void pb_free(void* p);
PB_API(pb_error) const char* pb_error(void);              /* the last error's message, "" after a success */
/* Loads the station from its descriptor's text (descriptor.toml), handed in by the host. Once. */
PB_API(pb_open) int32_t pb_open(const char* descriptor, size_t size);

/* A system: a station object type whose instance is a Model, made with its props (a JSON object; null or
   empty: its defaults). Its inputs and outputs are its linked block's ports, its parameters its number props. */
PB_API(pb_system_new) int32_t pb_system_new(const char* type, size_t type_size, const char* props, size_t props_size);
PB_API(pb_system_free) int32_t pb_system_free(int32_t system);
PB_API(pb_system_count) int32_t pb_system_count(int32_t system, int32_t what);
PB_API(pb_system_name) const char* pb_system_name(int32_t system, int32_t what, int32_t index);  /* null: see pb_error */
PB_API(pb_system_unit) const char* pb_system_unit(int32_t system, int32_t what, int32_t index);  /* "" when it has none */
PB_API(pb_system_kind) int32_t pb_system_kind(int32_t system);
/* Its parameters' values (as made), its initial state, and for a linear one A (n × n), B (n × m), C (p × n) and
   D (p × m), row-major. */
PB_API(pb_system_parameters) int32_t pb_system_parameters(int32_t system, double* p);
PB_API(pb_system_start) int32_t pb_system_start(int32_t system, double* x0);
PB_API(pb_system_matrices) int32_t pb_system_matrices(int32_t system, double* A, double* B, double* C, double* D);
/* f and g at time t, state x (n) and inputs u (m), with its discrete state now: dx (n) and y (p). */
PB_API(pb_system_f) int32_t pb_system_f(int32_t system, double t, const double* x, const double* u, double* dx);
PB_API(pb_system_g) int32_t pb_system_g(int32_t system, double t, const double* x, const double* u, double* y);

/* A hybrid system (articula#183): one with events (pb_system_count's PB_EVENTS > 0; its kind stays PB_KIND_ODE)
   keeps a discrete state outside x, which only its events change; f, g and the events read it. A host saves and
   restores it with x. PB_EVENTS is counted once, when the system is made; a later call giving another number of
   event functions is PB_E_FAILED. A run (pb_run_*) makes its own instances: a system's discrete state never
   reaches one. */
/* Its discrete state now (PB_DISCRETE values): after pb_system_new, its start. */
PB_API(pb_system_discrete) int32_t pb_system_discrete(int32_t system, double* d);
/* Sets it, as a host restoring a saved state does. */
PB_API(pb_system_set_discrete) int32_t pb_system_set_discrete(int32_t system, const double* d);
/* Its event functions at time t, state x (n) and inputs u (m), with its discrete state: g (PB_EVENTS). An event
   is a sign change of one of them. u always goes in (feedthrough or not). */
PB_API(pb_system_events) int32_t pb_system_events(int32_t system, double t, const double* x, const double* u, double* g);
/* Event `which` (0 .. PB_EVENTS − 1) at time t (Model::on_event): x (n) in and out, with its discrete state
   changed inside the system (pb_system_discrete reads it). PB_E_FAILED when the event throws, such as an event
   iteration that doesn't settle, or resizes the discrete state: x and the discrete state (its size included)
   are then as they were. */
PB_API(pb_system_event) int32_t pb_system_event(int32_t system, int32_t which, double t, double* x, const double* u);

/* A run on the clock, a major step at a time, with explicit settings (JSON: dt, duration, solver,
   solver_options, as graph.run's; null or empty: the station's). Its host paces it.
   - pb_run_flow: a flow (its graph), on its station (objects) with its variables, as a .psf has them. Its inputs
     are engine blocks. For a saved flow, pass its absolute folder as graph.flow_dir for relative file parameters.
   - pb_run_system: one system, its inputs given by pb_run_table or pb_run_callback before the first step (an input
     given neither is unwired). Its outputs come back from each step. */
PB_API(pb_run_flow) int32_t pb_run_flow(const char* graph, size_t graph_size, const char* station, size_t station_size,
                                        const char* variables, size_t variables_size, const char* settings, size_t settings_size);
PB_API(pb_run_system) int32_t pb_run_system(int32_t system, const char* settings, size_t settings_size);
/* A flow's series source, by node id, before its first step. Copies rows times (nondecreasing, equal times
   for event samples) and rows x columns values in row order. Both dimensions are positive. The source sets
   the width. Interpolation is PB_TABLE_LINEAR or PB_TABLE_HOLD. A second successful call replaces the data. */
PB_API(pb_run_data) int32_t pb_run_data(int32_t run, const char* node, size_t node_size, const double* times,
                                        const double* values, uint32_t rows, uint32_t columns, int32_t interpolation);
/* Input `input` from a table: `rows` times (increasing) and values. The module keeps a copy. */
PB_API(pb_run_table) int32_t pb_run_table(int32_t run, int32_t input, const double* times, const double* values, uint32_t rows,
                                          int32_t interpolation);
/* Input `input` from the host's u(t): paperboat_host.input (pb_host_input, below). Not guaranteed: the host computes it. */
PB_API(pb_run_callback) int32_t pb_run_callback(int32_t run, int32_t input);
/* The next major step: the pass at the run clock t, then the state advanced to the next step. Writes t (the run
   clock as the model saw it; a record's t is it rounded to the nanosecond, as the protocol's samples are), and for
   a system run its outputs there into y (p values; y may be null). PB_OK; PB_DONE from the run's last step, whose
   t, y and records are valid like any other's (the next call is PB_E_STATE); or a status < 0. */
PB_API(pb_run_step) int32_t pb_run_step(int32_t run, double* y, double* t);
/* The records sent since the last call: returns how many, and the buffers below hold them until the next call. */
PB_API(pb_run_records) int32_t pb_run_records(int32_t run);
PB_API(pb_run_record_data) const pb_record* pb_run_record_data(int32_t run);
PB_API(pb_run_values) const double* pb_run_values(int32_t run);
PB_API(pb_run_text) const char* pb_run_text(int32_t run);
/* A name a record refers to (node, port, components). The run keeps them all: an index never changes. */
PB_API(pb_run_name) const char* pb_run_name(int32_t run, uint32_t index);
/* The run's other messages since the last call (run.started, logs, the scene, run.progress, run.finished): JSON
   lines, NUL-terminated, valid until the next call. */
PB_API(pb_run_messages) const char* pb_run_messages(int32_t run);
PB_API(pb_run_free) int32_t pb_run_free(int32_t run);

/* The Station page (ABI 2, paperboat#301): what the page's protocol (paperboat/0) asks a station to compute, for a
   host that serves the page itself (Paperboat's station host): the handshake's catalog and starters, a station's
   scene, what its variables come to, analyses, a flow file's start, and runs. The host keeps the protocol's state
   (the station and variables the page set, a live client's variables) and passes it in; the module keeps nothing of
   it between calls. JSON goes in and comes out in the protocol's shapes. Text that comes out is the page's, valid until
   the next pb_page_* call on that page.
   - pb_page_new: a page, one per connection. `psf` is a flow file the host was started with (--psf), or empty; `run`
     is run settings over the station's own (station.toml's [run], PAPERBOAT_RUN), or empty.
   - pb_page_info: {"engine", "domain", "station_page", "run" (hello.run's settings, with "mode"), "missing_imports",
     "station" (the starter station, or null), "variables" (the defaults)}.
   - pb_page_hello: {"station_view", "flows", "catalog" (the catalog message), "graph" (the starter graph)}.
   - pb_page_show: the station as it shows with these variables: {"messages": [variables.values when report != 0,
     then the scene]}, or {"error", "kind": "variables" | "station", "at" (a variables error's place, or null)}.
   - pb_page_values: {"values"} (variables.values' values), or {"error", "kind": "variables", "at"}.
   - pb_page_analyse: analysis.request's answer, the analysis.result message.
   - pb_page_flow_start: {"graph", "station", "variables", "run" (or null), "misfits"}, or {"error"} for a file it can't
     read.
   Each returns null only when the call itself is refused (pb_error). */
PB_API(pb_page_new) int32_t pb_page_new(const char* psf, size_t psf_size, const char* run, size_t run_size);
PB_API(pb_page_free) int32_t pb_page_free(int32_t page);
PB_API(pb_page_info) const char* pb_page_info(int32_t page);
PB_API(pb_page_hello) const char* pb_page_hello(int32_t page);
PB_API(pb_page_show) const char* pb_page_show(int32_t page, const char* station, size_t station_size, const char* variables,
                                              size_t variables_size, int32_t report);
PB_API(pb_page_values) const char* pb_page_values(int32_t page, const char* variables, size_t variables_size);
PB_API(pb_page_analyse) const char* pb_page_analyse(int32_t page, const char* request, size_t request_size, const char* station,
                                                    size_t station_size, const char* variables, size_t variables_size);
PB_API(pb_page_flow_start) const char* pb_page_flow_start(int32_t page, const char* psf, size_t psf_size);
/* Optional ABI 3 page-run data (no new host imports): stage a copy for one active series source on this page. As
   pb_run_data, `times` has `rows` nondecreasing entries (equal times are events), and `values` has rows × columns
   entries in row order; both dimensions are positive. Interpolation is PB_TABLE_LINEAR or PB_TABLE_HOLD. A second
   successful call for the same node replaces its staged data. The page owns the batch until pb_page_run takes it,
   pb_page_data_discard clears it, or pb_page_free destroys it. A staging error clears the whole batch. The executing
   graph checks the receiver and its configured width before evaluation; pb_page_run consumes the batch at entry,
   even when its run arguments are invalid. */
PB_API(pb_page_data) int32_t pb_page_data(int32_t page, const char* node, size_t node_size, const double* times,
                                          const double* values, uint32_t rows, uint32_t columns,
                                          int32_t interpolation);
PB_API(pb_page_data_discard) int32_t pb_page_data_discard(int32_t page);
/* A run, as the page's graph.run asks (any flow the page runs: Step flows, run-once and a station's own executor too),
   to its end in this one call: settings (JSON) over the station's; paced in real time when the settings say so and
   `paced` != 0 (the module sleeps through its clock), never when it is 0 (a headless run). As it goes it calls the
   host, on the calling thread, with a handle `run` of its own:
   - paperboat_host.emit(run, text, size): a message that isn't a sample (run.started, scene, scene.patch, logs,
     run.progress, run.speed, run.finished, ...), JSON.
   - paperboat_host.records(run, count): `count` samples, before the next message, readable during this call with
     pb_run_record_data(run), pb_run_values(run), pb_run_text(run) and pb_run_name(run, index).
   - paperboat_host.poll(run): before it reads its live inputs, at every step and while it waits to keep real time.
     During it the host may call pb_page_keys, pb_page_tune and pb_page_speed for that run. It returns non-zero to
     stop the run (run.cancel).
   Returns PB_OK when the run is done, PB_CANCELLED when the host stopped it, PB_E_FAILED when it failed (pb_error
   says why), or another status < 0. */
PB_API(pb_page_run) int32_t pb_page_run(int32_t page, const char* id, size_t id_size, const char* graph, size_t graph_size,
                                        const char* station, size_t station_size, const char* variables, size_t variables_size,
                                        const char* settings, size_t settings_size, int32_t paced);
/* During paperboat_host.poll: the keys held down now and those pressed since the last poll (a JSON list of
   KeyboardEvent.code values); a changed variables list the run takes its tunable variables from (#75); a new speed
   (run.speed). */
PB_API(pb_page_keys) int32_t pb_page_keys(int32_t run, const char* keys, size_t keys_size);
PB_API(pb_page_tune) int32_t pb_page_tune(int32_t run, const char* variables, size_t variables_size);
PB_API(pb_page_speed) int32_t pb_page_speed(int32_t run, double speed);

/* The host's input u(t) for pb_run_callback. A station module imports it from its host as module
   "paperboat_host", name "input": double input(int32_t run, int32_t input, double t), and its entry sets it here
   when the module starts (a host that never uses callbacks gives one all the same, returning 0). A native build
   calls the function given here; with none, an input from the callback is 0. */
typedef double (*pb_host_input_fn)(void* user, int32_t run, int32_t input, double t);
/* The page run's calls to its host (pb_page_run): paperboat_host.emit, .records and .poll in a module. */
typedef void (*pb_host_emit_fn)(void* user, int32_t run, const char* text, size_t size);
typedef void (*pb_host_records_fn)(void* user, int32_t run, int32_t count);
typedef int32_t (*pb_host_poll_fn)(void* user, int32_t run);
#if defined(__wasm__)
void pb_set_host_input(pb_host_input_fn fn, void* user); /* the module's own: not exported */
void pb_set_page_host(pb_host_emit_fn emit, pb_host_records_fn records, pb_host_poll_fn poll, void* user);
#else
PB_API(pb_set_host_input) void pb_set_host_input(pb_host_input_fn fn, void* user);
PB_API(pb_set_page_host) void pb_set_page_host(pb_host_emit_fn emit, pb_host_records_fn records, pb_host_poll_fn poll, void* user);
#endif

#ifdef __cplusplus
}
#endif

#endif /* PAPERBOAT_SYSTEM_H */
