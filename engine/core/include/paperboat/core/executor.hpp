#pragma once

// How a graph runs: an Executor drives a Run (the graph made, the station, the domain
// state and the outputs so far) from start to end. The core has three:
// - clock: a Signal flow, every block once per clock step, for the run's duration;
// - once: a Signal flow evaluated a single time (a build, a query, an image);
// - steps: a Step flow (or a graph with stories): hats start paths, a path is at one block.
// A station with another run style (event-driven, a long job, an external solver) sets
// Station::executor and drives the same Run; it never touches the socket. Such an executor takes every step
// it gives advance() from next_step (a flow) or story_step (a Step flow): those end a step at each rate's hit,
// a story's end and a block's breakpoint (a Pulse's edge), so a step of its own would step over them.

#include <chrono>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <vector>

#include <paperboat/toolkit/model.hpp>
#include <paperboat/toolkit/variables.hpp>

#include "paperboat/core/cache.hpp"
#include "paperboat/core/run.hpp"
#include "paperboat/core/sample.hpp"

namespace paperboat::core {

// While alive, Context::node names the block (or station object) being called, so what it
// logs is tagged with its id. If the call throws, the id is kept: the run reports which
// block failed. (The run's own hot paths, the pass and the solver's evaluations, set and clear Context::node
// around each call without a guard, #258: a call that throws leaves it set, and Run::end reports that block.)
class Calling {
 public:
  Calling(toolkit::Context& ctx, std::string_view node, std::string& failed);
  ~Calling();
  Calling(const Calling&) = delete;
  Calling& operator=(const Calling&) = delete;

 private:
  toolkit::Context& ctx_;
  std::string& failed_;
};

// While alive, the run is at a point inside a step (Context::minor): blocks with modes keep them.
struct Minor {
  explicit Minor(toolkit::Context& c) : ctx(c), was(c.minor) { ctx.minor = true; }
  Minor(const Minor&) = delete;
  Minor& operator=(const Minor&) = delete;
  ~Minor() { ctx.minor = was; }
  toolkit::Context& ctx;
  bool was;
};

// A discrete sample time of its own (#126): hits at offset + k·period, s.
struct Rate {
  double period = 0, offset = 0;
  auto operator<=>(const Rate&) const = default;
};

class Run {
 public:
  // `cache`: where a run that evaluates once finds the outputs of earlier runs and keeps its
  // own (see evaluate); null: every block is called.
  // `records`: where the monitors' samples go (sample.hpp); null: through `emit` as `signal` messages.
  Run(std::string id, const Station& station, RunSettings settings, Emit emit, KeysNow keys, std::stop_token stop,
      VariablesNow tune = nullptr, SpeedNow speed = nullptr, RunCache* cache = nullptr, Records records = nullptr);

  // Makes the station and graph (references to `variables` resolved first, #36), runs them
  // with the station's executor (or the default) and reports the end. Returns "done",
  // "failed" or "cancelled".
  std::string go(const json& graph, const json& station, const json& variables = nullptr,
                 std::vector<SeriesInput> series = {});
  // go() in parts, for a run taken a step at a time (SteppedRun): start() makes the station and graph and plans
  // the run as go() does, and returns false when that failed (the run has then finished, failed); end() reports
  // the end as go() does: with a status, or "failed" with what a step threw.
  bool start(const json& graph, const json& station, const json& variables = nullptr,
             std::vector<SeriesInput> series = {});
  // Give data to a constructed series receiver. Throws std::out_of_range for a missing node and
  // std::invalid_argument for a node that is not an active receiver or has a different width.
  void set_series_data(std::string_view node, uint32_t columns, toolkit::SeriesData data);
  std::string end(const std::string& status);
  std::string end(const std::exception& error);

  // ---- For executors ----
  Graph& graph() { return g_; }
  const StationObjects& station() const { return objects_; }
  const RunSettings& settings() const { return settings_; }
  toolkit::Context& context() { return ctx_; }

  // Sets the run clock and reads the keys held in the UI now.
  void at_time(double t);
  // The next major step: the clock step, which is every discrete block's sample hit; with
  // anything continuous and nothing discrete (sample_times), the step the run's solver would take
  // next (Solver::next_step; with no continuous state, an adaptive solver's largest), at most max_step (0: a fiftieth of the run, as Simulink's auto) and
  // never past `left` (0: no end). The executor puts it in the context's dt for advance(); the next
  // pass then sees it as the step since the last one, as dt always was.
  // `t`: the run clock now. A block's own sample time (Rate) forces a major step at each of its hits, and a
  // block's breakpoint (a Pulse's edge) one there.
  double next_step(double t, double left);
  // A Step flow's next step from `t`: the clock step (back onto its grid after an event), ending at an
  // active story's end (#126) or a block's breakpoint.
  double story_step(double t);
  // Every signal block outside stories, once, in order. Returns the monitors' samples
  // (flat records, sent by frame()), in a buffer of the run's that the next pass() fills again (#258, E1b).
  const Samples& pass();
  Samples pass_over(const std::vector<std::string>& order);
  Samples pass_over(const std::vector<Node*>& order);
  // The same into `samples`, which it clears first: a buffer kept from pass to pass, no vector made (#258, E1b).
  void pass_over_into(const std::vector<Node*>& order, Samples& samples);
  // A Scope (or a Graph) is an instrument: its samples go out on every pass, not once per frame. This
  // sends those and returns the other monitors' samples for frame(); the second form keeps those in `samples`.
  Samples emit_scope_samples(Samples samples);
  void emit_scope_samples_in(Samples& samples);
  bool is_scope_sample(const Sample& sample) const;
  // One block of a run that evaluates once: its outputs from the run's cache when nothing it
  // depends on changed since a run computed them (node.state "cached", the logs, metrics and
  // frame it sent shown again), else called like pass_over({id}) (node.state "running", then
  // "done") and, if it may be reused, kept in the cache for the next run. Returns its samples.
  Samples evaluate(const std::string& id);
  // How many blocks evaluate() took from the cache so far.
  int reused() const { return reused_; }
  // What step blocks report (a progress, a lap), for the next pass; or what one step block
  // reports now, for the blocks after it on the path.
  void store_step_outputs();
  void store_step_outputs(const std::string& node);
  // After a pass: station objects move under their linked blocks' inputs, then the domain
  // state. Returns a message if the domain ends the run.
  std::optional<std::string> advance();
  // Sends samples, the scene's changes and the run's progress; waits to keep real time, at the
  // speed the UI asked for last (#219). The progress goes out when it moved visibly (#258): by a thousandth of the
  // run at least, or to its end; every frame of a run in real time.
  void frame(const Samples& samples, std::optional<double> progress);
  // The whole scene, with what blocks show (after a run-once).
  json scene(bool with_blocks) const;

  // The block at node `node` is being called (see Calling).
  [[nodiscard]] Calling calling(std::string_view node) { return {ctx_, node, failed_}; }
  // Its inputs now (a buffer of its own, valid until it is asked again). Unconnected ones are absent.
  const toolkit::Values& inputs_of(const Node& node);
  // The outputs' shape (#258): bumped whenever a node's output ports change, so wires look their source up again.
  std::uint64_t outputs_shape_ = 1;
  // `next` as `out`, value by value in place when it has the same ports (no map node made or freed, the wires'
  // places stay good), else whole, with the shape bumped.
  void set_outputs(toolkit::Values& out, toolkit::Values&& next);
  // A numeric block's inputs (#258) in port order (absent: 0), with which are wired: in place in the run's slots, or
  // gathered into node.x. Good until the next call for this node.
  struct Numbers {
    std::span<const double> x;
    std::uint64_t wired = 0;
  };
  Numbers numbers_in(const Node& node);
  // Where a numeric node writes its outputs (#258, E1b): its slots, else node.y; all 0 when given.
  std::span<double> numbers_out(Node& node);
  // `y` (numbers_out's) as its outputs: written once (Node::written) and into its Values for a reader of Values.
  void put_numbers(Node& node, std::span<const double> y);
  // `y` into the node's Values, in place.
  void put_values(Node& node, std::span<const double> y);
  // Calls a numeric node's step_into: its outputs from its inputs into `out` (feedthrough), or its inputs taken.
  void step_numbers(Node& node, toolkit::NumericBlock& block, std::span<double> out);
  // A node's outputs as Values, for a host that reads them (the station ABI's on_pass): a node whose outputs live in
  // the run's slots alone (#258, E1b) has them written there first.
  const toolkit::Values& outputs_of(Node& node);

  // True once the user cancelled; logs it. The executor then returns "cancelled".
  bool cancelled();
  void emit(const json& message) { emit_(message); }
  // Sends samples to the run's Records (sample.hpp), in order with what it emits.
  void emit_samples(std::span<const Sample> samples) {
    if (!samples.empty()) records_(samples);
  }
  void log(std::string_view level, std::string_view text);
  // node.state: queued (waits its turn in this run), running, done, cached (reused), failed.
  void node_state(std::string_view node, std::string_view state);

 private:
  std::string finish(const std::string& status);
  void fail(const std::string& node, const std::string& text);
  std::vector<const toolkit::Block*> blocks() const;
  // Takes a changed variables list (#75): each tunable variable's new value reaches the Variable
  // blocks and the number params bound to it, between two steps.
  void tune(const json& list);
  // Takes `next` (a variables list) as the run's: formulas follow, bound params change on
  // their blocks. A list the variables refuse is ignored with a warning.
  void apply_variables(const json& next);
  // A block's Context::set_variable (#166): checked now, kept in `pending_` until the end of the pass.
  bool set_variable(std::string_view name, const toolkit::Value& value);
  // The end of a pass: applies what blocks set, and tells the UI (variables.patch).
  void commit_variables();
  bool change_param(Node& node, const toolkit::ParamDef& def, double value);
  // Context::metric, monitor_state and frame (#17): checked, then sent (a frame at most ~20 a
  // second per block; the rest waits in `frames_` for flush_frames).
  void metric(std::string_view node, std::string_view series, std::optional<double> x, double y, std::string_view unit);
  void monitor_state(std::string_view node, toolkit::MonitorState state, double value, std::string_view port);
  void frame_of(std::string_view node, const toolkit::Frame& frame);
  // Sends the latest frame of each block that has one waiting: those whose last was ~50 ms ago
  // (a clock frame's end), or `all` (the end of a block in a run-once, of the run).
  void flush_frames(bool all);
  // Sends a metric, monitor.state or frame message; a block evaluate() records keeps it.
  void send_event(json message);
  // Warns once per `key` in the Console, tagged with the block.
  void warn_once(std::string_view node, const std::string& key, const std::string& text);
  // A run as fast as it can runs live instead, at 1×, saying so (run.speed, a log), with an
  // interactive block (a Key, a Switch, a Speaker), a tunable variable, or no end.
  void live();
  // A new speed from the UI, if one came (#219): pacing goes on from where it is at that speed,
  // and the UI hears it took it (run.speed).
  void take_speed();
  // Waits until the wall clock reaches the run clock at the run's speed, taking a new speed
  // while it waits; warns when computation has fallen behind.
  void pace();

  // What a block whose outputs may be reused is, for the cache: type, ports, params, text,
  // lanes, the run's dt and solver, its files. None for a block that is always called.
  std::optional<std::string> cache_signature(const Node& node) const;
  // A signal block's (or linked block's) outputs for this pass, into outputs_.
  void give_outputs(Node& node);
  // An algebraic loop's torn outputs, solved by Newton's method (Graph::loops), into outputs_;
  // pass_over does it as it reaches the loop. Its blocks are called many times: a stateless one
  // by step(), one with state by Block::outputs_for. Throws GraphError when it can't.
  void solve_loop(const Loop& loop);

  // What the block evaluate() is calling depends on and does besides its outputs.
  struct Recording {
    std::string node;
    std::map<std::string, std::optional<toolkit::Value>, std::less<>> variables;  // read
    std::vector<std::pair<std::string, std::string>> logs;                        // written
    std::vector<json> events;  // metric and monitor.state messages it sent, then its last frame
    bool set_variable = false;  // a side effect: not reused
  };

  std::string id_;
  const Station& spec_;
  RunSettings settings_;
  Emit emit_;
  Records records_;
  KeysNow keys_now_;
  VariablesNow tune_now_;
  SpeedNow speed_now_;
  std::stop_token stop_;
  toolkit::KeySet keys_;
  std::string failed_;  // the block that threw, if one did
  toolkit::LogFn log_;
  toolkit::ProgressFn progress_;
  toolkit::SetVariableFn set_variable_;
  toolkit::VariableReadFn variable_read_;
  toolkit::MetricFn metric_;
  toolkit::MonitorStateFn monitor_state_;
  toolkit::FrameFn frame_;
  std::map<std::string, int, std::less<>> metric_next_;           // "node\nseries" → its next index
  std::map<std::string, std::string, std::less<>> monitor_said_;  // "node\nport" → its last monitor.state
  std::map<std::string, json, std::less<>> frames_;               // node → its latest frame, not yet sent
  std::map<std::string, std::chrono::steady_clock::time_point, std::less<>> frame_sent_;  // node → last frame
  RunCache* cache_ = nullptr;
  std::optional<Recording> recording_;
  int reused_ = 0;
  bool evaluated_ = false;  // evaluate() ran: a run that ends done drops other nodes' entries
  json pending_;  // the variables list with this pass's set_variable writes; null when none
  std::map<std::string, std::chrono::steady_clock::time_point, std::less<>>
      progress_sent_;  // node → last node.progress
  double progress_framed_ = -1;
  // pass()'s samples, the Scopes' when a pass has others too, and log_between()'s: kept from pass to pass (#258)
  Samples pass_samples_, scope_samples_, between_samples_;  // the fraction of the last run.progress frame() sent
  // Pacing's anchor (#219): run time pace_t_ was due at wall time pace_wall_, at settings_.speed
  // since. A speed change moves it to now, so the run neither jumps ahead nor stalls.
  std::chrono::steady_clock::time_point pace_wall_{};
  double pace_t_ = 0;
  bool paced_ = false;
  // Sample times (#108, #126, as Simulink's). Continuous: the Models on the run's solver, blocks with
  // continuous states, blocks declared continuous (f(t): a Sine) and pure blocks fed by any of them;
  // the run integrates their states in one solver and evaluates those blocks at its minor steps.
  // Discrete: the rest, which run only at sample hits (every clock step), forced major-step times.
  // Constant: declared (a Number), or fed only by constants. Inherited: a pure block takes its
  // inputs' (continuous if any is, else discrete if any is, else constant). Sent as run.sample_times.
  struct Continuous {
    toolkit::Model* model = nullptr;  // a Model's state, else
    toolkit::NumericModel* numeric = nullptr;  // (that Model, when it is one of numbers: no maps, #258)
    Node* block = nullptr;            // a block's continuous states
    const Node* linked = nullptr;     // the Model's linked block, if it has one: its inputs
    const StoryStep* story = nullptr; // the story it is in, if any: integrated only while it is active
    std::size_t size = 0;
    toolkit::solve::State scratch = {};  // its part of a minor step's state, reused
  };
  // A NumericModel's inputs as numbers (#258): its linked block's, else all 0.
  std::span<const double> model_inputs(const Continuous& c);
  // The pass on slots (#258, E1b): the numeric nodes' outputs, one buffer of doubles made by plan() and never
  // resized while the run lasts; slot 0 is always 0 (an unwired input). zeros_: as many 0s as any node has inputs.
  std::vector<double> slots_ = {0.0};
  std::vector<double> zeros_ = {};
  std::vector<toolkit::Entity> frame_entities_ = {};  // a frame's, reused (Run::frame)
  void sample_times();
  // dX/dt at (t, X) for every continuous state, the continuous blocks evaluated there.
  toolkit::solve::State derivatives(double t, const toolkit::solve::State& x);
  // The same into dx (x's size): the solver's f (#258).
  void derivatives_into(double t, std::span<const double> x, std::span<double> dx);
  void put_states(std::span<const double> x);
  std::vector<Continuous> continuous_;
  std::vector<Node*> minor_;  // what the derivatives evaluate, in order: what a continuous state reads
  // the held discrete outputs the minor steps read, and their value at the last hit
  struct Held {
    PortRef from;
    std::optional<toolkit::Value> last = {};
    // a numeric source's (#258, E1b): its output's slot, and whether it had given it at the last hit, and as what
    const Node* source = nullptr;
    std::uint32_t slot = 0;
    bool had = false;
    double number = 0;
  };
  std::vector<Held> held_;
  bool hits_ = false;               // discrete blocks: every major step is a sample hit (the clock step)
  bool continuous_blocks_ = false;  // anything continuous (a state, or f(t) as a Sine): it follows the solver's steps
  // Logging inside a major step (#126 c, RunSettings::refine and output_step): the continuous blocks and the
  // monitors, in order (empty: only the major steps are logged), and whether a pass is at such a point.
  std::vector<Node*> logged_;
  // Zero crossings and events (#114): the continuous blocks, in order; whether the last step had any functions
  // to watch (until it has none); whose each is ((continuous_ index, event) for a Model's, kNoModel for a
  // block's); and those the last event left at zero.
  std::vector<Node*> continuous_nodes_;
  std::vector<Node*> breakpoint_nodes_;  // the continuous ones with breakpoints (a Pulse on the clock): steps end there
  std::map<const Node*, const StoryStep*> story_of_node_;  // a continuous node's story: evaluated while it is active
  bool asleep(const Node* n) const {
    const auto s = story_of_node_.find(n);
    return s != story_of_node_.end() && !s->second->active();
  }
  bool crossings_ = true;
  static constexpr std::size_t kNoModel = static_cast<std::size_t>(-1);
  std::vector<std::pair<std::size_t, std::size_t>> crossing_owner_;
  std::vector<double> rest_side_;  // the side each function was on before the last event left it at zero (0: none)
  struct Chatter {
    double last = -1e300;  // its last event, s
    int close = 0;  // events in a row closer than 1e-6 s
    bool on = false;  // chattering: taken at each step's end, no longer ending steps
  };
  std::map<std::pair<std::size_t, std::size_t>, Chatter> chatter_;  // by owner (kNoModel, index for a block's)
  // Where the minor steps' blocks were evaluated last (#258, E1b): on a solver whose last evaluation is at the step's
  // end (rk45's last stage), advance()'s f keeps the state of an evaluation at the step's end time `memo_t_`.
  // crossings() at that very point, bit for bit, with no pass, other evaluation or param change since
  // (`memo_valid_`), evaluates only `crossings_rest_`, the continuous blocks the minor steps don't.
  bool memo_valid_ = false;
  std::uint64_t memo_params_ = 0;
  double memo_t_ = 0;
  std::vector<double> memo_x_;
  std::vector<Node*> crossings_rest_;
  void memo_minor(double t, std::span<const double> x);
  bool at_memo(double t, std::span<const double> x) const;
  // The functions at (t, x) into g, which it clears first.
  void crossings(double t, const toolkit::solve::State& x, toolkit::solve::State& g);
  // advance()'s per step, reused from step to step (#258, E1b): the state at the step's ends, the event functions
  // there and at a bisection's midpoint, whose each is, and which fired
  toolkit::solve::State step_x0_, step_x1_, step_g0_, step_g1_, step_g_;
  std::vector<std::pair<std::size_t, std::size_t>> step_owners_, step_events_;
  std::vector<bool> step_fired_;
  // The continuous states now, in continuous_'s order, into x (#258, E1b: a numeric block's with no vector made)
  void states_into(toolkit::solve::State& x);
  // The event functions once per step end (#258): what the last step's end gave (end_g_), with what they were
  // functions of then (end_inputs_: the time, then each function's inputs and a Model's state, as crossings()
  // read them; end_x_: the state), is the next step's start when all of it is the same, bit for bit, after the
  // pass. crossings() writes what it read into crossing_inputs_, and whether every function's inputs are numbers
  // it can keep (crossing_inputs_ok_: not a Values block's or Model's, not a story's until).
  bool end_crossings_hold(double t, std::span<const double> x);
  void crossing_inputs_of_owners(double t, std::vector<double>& out);
  bool crossings_reusable_ = false;  // no domain state, station object stepping itself, story or Step flow
  bool end_valid_ = false;
  std::uint64_t params_epoch_ = 0, end_epoch_ = 0;  // bumped when a block's param changes during the run
  toolkit::solve::State end_g_, end_x_;
  std::vector<double> end_inputs_, crossing_inputs_, inputs_now_;
  bool crossing_inputs_ok_ = true;
  bool logging_ = false;
  bool on_output_grid(double t) const;
  void log_between(double t0, double h, const toolkit::solve::State& x0, const toolkit::solve::State& f0,
                   const toolkit::solve::State& x1);
  // Blocks with a sample time of their own (#126): they run only at its hits, their outputs held between, and
  // their dt is the time since their last hit. rates_: every such rate, fastest first.
  // (Node::rate_period, Node::on_clock: discrete blocks at the clock's rate run at its hits only.)
  std::vector<Rate> rates_;
  static bool hit(const Rate& r, double t);
  double base_step(double t, double left);
  double to_breakpoint(double t, double h) const;
  // How the run's solver took part (run.finished.integrated): "none", "clock" or "solver"; "" before it is known.
  std::string integrated_;
  std::unique_ptr<toolkit::solve::Solver> solver_;  // the run's, over every continuous state
  // Each entity as the page last had it (the scene, then the patches): frames send what changed.
  std::map<std::string, json, std::less<>> shown_;
  json changed(json patch);
  std::chrono::steady_clock::time_point last_lag_warn_{};
  toolkit::Context ctx_;
  json graph_given_;  // as the UI sent it, references and all (to resolve again when a variable is tuned)
  json station_given_;
  json variables_given_;  // the variables list now: the run's own, with each tunable one's latest value
  toolkit::Variables vars_;  // ... resolved
  toolkit::Values live_variables_;  // ... for Context::variable
  std::set<std::string> told_;  // "block.param" the user was told takes a change only with the next run
  StationObjects objects_;
  std::unique_ptr<toolkit::DomainState> state_;
  Graph g_;
  std::map<std::string, toolkit::Values> outputs_;  // an entry per node, never erased: Node::out points into it
  std::vector<Node*> order_;  // g_.order's nodes
  void plan();
  void plan_slots();  // the pass on slots (#258, E1b): Node::out_slot and its readers
  std::vector<Node*> nodes_of(const std::vector<std::string>& ids);
  std::map<std::string, Samples, std::less<>>
      story_samples_;  // monitor → its latest story pass's samples, until the next frame
  std::vector<char> scope_series_;  // by Sample::series: a Scope's or a Graph's (plan())
};

// Runs a graph. One a station supplies steps the run through Run::next_step or Run::story_step (see the top).
class Executor {
 public:
  virtual ~Executor() = default;
  // Runs `run` to its end. Returns "done", or "cancelled" once run.cancelled() said so.
  // Throws to fail the run (a GraphError names the block at fault).
  virtual std::string execute(Run& run) = 0;
};

// The clock executor's loop, a major step at a time (#256): clock_executor() takes every step, a station
// module's ABI one per call. Logs what it runs when made.
class ClockSteps {
 public:
  explicit ClockSteps(Run& run);
  // One major step: a pass, the station objects and the domain state advanced over it, a frame when one is due.
  // Returns false once it was the run's last (its duration reached, or the domain state ended the run).
  bool step();
  // The run clock at the start of the next step (after the last: where the last one started).
  double t() const { return t_; }
  // Called after each step's pass, before the station objects advance: what the pass gave is in the graph's
  // outputs then (the solver's minor steps overwrite them as it advances).
  std::function<void()> on_pass = {};

 private:
  Run& run_;
  int steps_ = 0;  // the clock steps in the duration (0: no end)
  double eps_ = 0;  // how close to the duration counts as there
  bool fixed_ = true;  // every step so far the clock step: t is k·dt, as it always was
  double t_ = 0, framed_ = 0;
  int k_ = 0;
  bool over_ = false;
};

std::unique_ptr<Executor> clock_executor();
std::unique_ptr<Executor> once_executor();
std::unique_ptr<Executor> step_executor();

// The core's choice: steps if the graph has step blocks or stories, else once or clock by
// the settings' mode.
std::unique_ptr<Executor> default_executor(const Graph& graph, const RunSettings& settings);

// A clock run taken a major step at a time (the station ABI, #256): core::run's run, with the same messages and
// records in the same order, but its caller asks for each step and paces it. It runs as fast as it can
// (RunSettings::real_time off, speed 0): the host keeps real time. A Step flow, a run-once and a station's own
// executor run only through core::run: such a run fails at once, and unsupported() says why. It has no stop token:
// a host stops it by no longer calling step() and destroying it.
class SteppedRun {
 public:
  SteppedRun(std::string id, const json& graph, const json& station, const Station& spec, Emit emit,
             const json& settings = nullptr, const json& variables = nullptr, Records records = nullptr);
  ~SteppedRun();
  SteppedRun(const SteppedRun&) = delete;
  SteppedRun& operator=(const SteppedRun&) = delete;
  // Takes the next major step. Returns false once the run has finished; status() then says how.
  bool step();
  // The run clock at the start of the next step.
  double t() const;
  // "" while it runs, then "done" or "failed".
  const std::string& status() const { return status_; }
  // Whether it failed because the graph doesn't run on the clock (a Step flow, a run-once, its own executor).
  bool unsupported() const { return unsupported_; }
  // The run, for its graph and station (null when its settings were refused).
  Run* run() { return run_.get(); }
  // Called after each step's pass (ClockSteps::on_pass), with the run: set before the first step.
  void on_pass(std::function<void(Run&)> f);

 private:
  RunSettings settings_;
  std::unique_ptr<Run> run_;
  std::unique_ptr<ClockSteps> steps_;
  std::string status_;
  bool unsupported_ = false;
};

}  // namespace paperboat::core
