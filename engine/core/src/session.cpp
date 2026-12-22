#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <condition_variable>
#include <deque>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <memory>
#include <optional>
#include <string_view>
#include <thread>
#include <unordered_map>

#include "paperboat/core/process.hpp"
#include "paperboat/core/said.hpp"
#include "paperboat/core/server.hpp"
#include "paperboat/core/station_manager.hpp"
#include "paperboat/core/cache.hpp"
#include "paperboat/core/record.hpp"
#include "paperboat/core/results.hpp"

#include <paperboat/toolkit/installer.hpp>
#include <paperboat/toolkit/platform.hpp>
#include <paperboat/toolkit/variables.hpp>
#include <paperboat/toolkit/wasm_plugin.hpp>

#ifndef PAPERBOAT_VERSION  // set by engine/core/CMakeLists.txt from the project version
#define PAPERBOAT_VERSION "0.0.0-dev"
#endif

namespace paperboat::core {

namespace {
// A shared station is a dedicated process. Keep its page sessions isolated
// but give their runs one FIFO. A disconnected page stops its jthread, so a
// waiting request cannot outlive its session or run after a reconnect.
class SharedTurn {
  static inline std::mutex mutex_;
  static inline std::condition_variable_any ready_;
  static inline std::deque<const SharedTurn*> line_;

 public:
  bool queued;
  SharedTurn() {
    std::lock_guard lock(mutex_);
    queued = !line_.empty();
    line_.push_back(this);
  }
  SharedTurn(const SharedTurn&) = delete;
  SharedTurn& operator=(const SharedTurn&) = delete;
  ~SharedTurn() {
    {
      std::lock_guard lock(mutex_);
      std::erase(line_, this);
    }
    ready_.notify_all();
  }
  bool wait(std::stop_token stop) const {
    std::unique_lock lock(mutex_);
    return ready_.wait(lock, stop, [this] { return line_.front() == this; }) && !stop.stop_requested();
  }
};

// set_schema_keys's: read on every emit, so a flag first and the map only when one was given
std::atomic<bool> g_schema_keys_set{false};
std::mutex g_schema_keys_mutex;
std::shared_ptr<const SchemaKeys>& g_schema_keys() {
  static std::shared_ptr<const SchemaKeys> keys;
  return keys;
}
std::shared_ptr<const SchemaKeys> schema_keys() {
  if (!g_schema_keys_set.load(std::memory_order_acquire)) return nullptr;
  std::lock_guard lock(g_schema_keys_mutex);
  return g_schema_keys();
}
// An object with only the keys `name` accepts (all of them when it isn't listed); `type` always stays
void keep_accepted(json& object, const SchemaKeys& keys, const std::string& name) {
  const auto accepted = keys.find(name);
  if (!object.is_object() || accepted == keys.end() || accepted->second.empty()) return;
  for (auto it = object.begin(); it != object.end();) {
    if (it.key() != "type" && std::ranges::find(accepted->second, it.key()) == accepted->second.end())
      it = object.erase(it);
    else ++it;
  }
}
// A message as the engine the host serves for accepts it: its own keys by its `type`, each of its `toolkits` by
// ToolkitStatus (a hello's and a toolkits.status's)
json fit_to_schema(json msg, const SchemaKeys& keys) {
  if (!msg.is_object()) return msg;
  keep_accepted(msg, keys, msg.value("type", ""));
  if (const auto t = msg.find("toolkits"); t != msg.end() && t->is_array())
    for (auto& entry : *t) keep_accepted(entry, keys, "ToolkitStatus");
  return msg;
}
}  // namespace

void set_schema_keys(SchemaKeys keys) {
  std::lock_guard lock(g_schema_keys_mutex);
  const bool any = !keys.empty();
  g_schema_keys() = any ? std::make_shared<const SchemaKeys>(std::move(keys)) : nullptr;
  g_schema_keys_set.store(any, std::memory_order_release);
}

struct Session::State {
  State(std::unique_ptr<Page> p, Send s, Session::Remote r, Session::Live l)
      : page(std::move(p)),
        info(page->info()),
        send(std::move(s)),
        remote(std::move(r)),
        live(std::move(l)),
        // Always the station's starter, what a flow file's overrides are against: a file it was started
        // with (--psf) goes to the page whole in psf.load, which applies it as File › Open does (#261).
        station(info.station),
        variables(info.variables) {}

  std::unique_ptr<Page> page;  // what computes: the station's code here, or its module in a station host (page.hpp)
  const PageInfo& info;
  Send send;
  Session::Remote remote;  // variables.set from a live client (Julix): the server shares them
  Session::Live live;      // what the live client last sent, as the server keeps it
  // The flow's variables and, under the names it doesn't use, the live client's (never while holding `mutex`:
  // the server's lock is taken).
  json with_live(const json& own) const { return toolkit::with_live(own, live ? live() : json::array()); }
  // The folder the station's WebAssembly plugins read (PageInfo::opened_folder): the page's, "" for none; nullopt for
  // a station that gives them its own.
  std::optional<std::filesystem::path> opened() {
    if (!info.opened_folder) return std::nullopt;
    std::lock_guard lock(mutex);
    return folder;
  }
  // Only the graph sent to the engine needs this context. Keep the saved graph portable.
  json graph_with_flow_folder(const json& msg) const {
    json graph = msg.value("graph", json::object());
    const std::filesystem::path file = msg.value("flow_file", page->initial_flow.string());
    if (file.is_absolute() && graph.is_object()) graph["flow_dir"] = file.parent_path().generic_string();
    return graph;
  }
  std::mutex mutex;  // guards keys, station and variables: the socket thread writes, the run thread reads
  toolkit::KeySet keys;
  toolkit::KeySet pressed;  // pressed since the run last read the keys: a short tap still shows for one pass
  json station;
  json variables;  // the list (#36): the station's defaults until the UI sets its own
  std::filesystem::path folder;  // the folder the page has open (`workspace`), "" for none: read by opened()
  std::optional<json> tuned;  // the list the UI sent during a run (#75), until the run takes it
  std::optional<double> speed;  // the speed the UI asked for during a run (run.speed, #219), until the run takes it
  std::shared_ptr<RunResults> results;  // the run's results (simplicial#465), told when something live feeds it
  int runs = 0;
  std::atomic<int> live_run{0};  // the number of the run that is going, else 0
  std::atomic<bool> closed{false};  // the socket closed: sends are dropped
  std::mutex toolkit_mutex;
  std::string busy_toolkit;
  std::string busy_action;
  std::jthread toolkit_task;
  std::jthread machine_task;  // `engine.machine`: Podman's machine being made
  bool making_machine = false;  // guarded by toolkit_mutex

  // Samples go out in batches (pb, signals): one `signals` message per 30 ms holds every sample
  // taken in that time, instead of a message each (a run as fast as it can sent ~19,000 a second
  // and the page could not keep up). Slower samples go out one by one, as they come. What a pass
  // also sends as state rides along: the newest run.progress, and the scene.patch entities merged
  // by id, a patch per kFrame of *sim* time (each stamped with its run clock), so a run as fast as
  // it can still leaves the Station's motion for a replay. Anything else sends the batch first, so
  // the order holds. The flusher sends a batch that a pause left.
  static constexpr auto kBatch = std::chrono::milliseconds(30);
  std::mutex out;  // the batch, and the order of what goes out
  std::vector<json> batch;
  std::optional<json> progress;      // the newest run.progress of the batch
  static constexpr double kFrame = 1.0 / 30;  // s of sim time a scene.patch merges
  json patched = json::array();      // the batch's scene.patch entities since patched_from, merged by id
  std::map<std::string, std::size_t> patched_at;
  std::optional<double> patched_from, patched_t;  // the run clock of the first and last patch merged
  std::vector<json> patches;         // the batch's earlier merged patches, in order
  std::chrono::steady_clock::time_point batch_since;
  std::atomic<std::thread::id> sender{};  // the thread inside send(): its close can't tear this down
  /** Marks this thread as the sender while `out` is held. */
  struct Sending {
    std::atomic<std::thread::id>& who;
    explicit Sending(std::atomic<std::thread::id>& w) : who(w) { who = std::this_thread::get_id(); }
    ~Sending() { who = std::thread::id{}; }
  };
  std::condition_variable_any wake;
  std::jthread flusher{[this](std::stop_token stop) {
    std::unique_lock lock(out);
    while (!stop.stop_requested()) {
      wake.wait_for(lock, stop, kBatch, [] { return false; });
      if (pending() && std::chrono::steady_clock::now() - batch_since >= kBatch) {
        Sending mark(sender);
        flush();
      }
    }
  }};
  struct Messages;  // the page's messages' handlers (on_message)

  std::jthread run;  // declared last: destroyed (stopped and joined) before the rest

  ~State() {
    // Stop every thread that sends, then wait out a send still in flight on another thread (a
    // close found by it deferred this teardown), before the batch and its mutex go.
    run = {};
    toolkit_task = {};
    machine_task = {};
    flusher = {};
    std::lock_guard lock(out);
  }

  /** Send what the batch holds: one sample as itself, more as one `signals` (call with `out` held). */
  bool pending() const { return !batch.empty() || progress || !patched.empty() || !patches.empty(); }
  /** The merged patch into `patches`, stamped with the run clock of the last one in it. */
  void close_patch() {
    if (patched.empty()) return;
    json msg = {{"type", "scene.patch"}, {"entities", std::move(patched)}};
    if (patched_t) msg["t"] = *patched_t;
    patches.push_back(std::move(msg));
    patched = json::array();
    patched_at.clear();
    patched_from.reset();
    patched_t.reset();
  }
  void flush() {
    if (!batch.empty() && !closed)
      send(batch.size() == 1 ? batch.front().dump() : json{{"type", "signals"}, {"list", std::move(batch)}}.dump());
    batch.clear();
    close_patch();
    for (auto& p : patches)
      if (!closed) send(p.dump());
    patches.clear();
    if (progress && !closed) send(progress->dump());
    progress.reset();
  }
  void emit(const json& given) {
    if (closed) return;
    std::optional<json> fitted;  // an older engine's schema, when the host gave one (set_schema_keys)
    if (const auto accepted = schema_keys()) fitted = fit_to_schema(given, *accepted);
    const json& msg = fitted ? *fitted : given;
    std::lock_guard lock(out);
    Sending mark(sender);
    const std::string type = msg.is_object() ? msg.value("type", "") : "";
    if (type == "signal" || type == "run.progress" || type == "scene.patch") {
      const auto now = std::chrono::steady_clock::now();
      if (!pending()) batch_since = now;
      if (type == "signal") {
        batch.push_back(msg);
      } else if (type == "run.progress") {
        progress = msg;
      } else {
        const std::optional<double> t =
            msg.contains("t") && msg["t"].is_number() ? std::optional(msg["t"].get<double>()) : std::nullopt;
        if (t && patched_from && *t - *patched_from >= kFrame) close_patch();
        if (t && !patched_from) patched_from = t;
        if (t) patched_t = t;
        for (const auto& entity : msg.value("entities", json::array())) {
          const std::string id = entity.value("id", "");
          if (auto at = patched_at.find(id); at != patched_at.end()) {
            patched[at->second].update(entity);  // later fields win
          } else {
            patched_at[id] = patched.size();
            patched.push_back(entity);
          }
        }
      }
      if (now - batch_since >= kBatch) flush();
      return;
    }
    flush();
    send(msg.dump());
  }
  void log(const std::string& level, const std::string& text) {
    emit({{"type", "log"}, {"level", level}, {"text", text}});
  }
  // An error of the catalogue's (web/src/messages.ts): its words, and its id as `msg`, which the page toasts with
  // Learn more on its page
  void log(const Said& said) { emit({{"type", "log"}, {"level", "error"}, {"text", said.what()}, {"msg", said.id}}); }
  // The build this station runs from: the nearest folder above its executable with a CMakeCache.txt,
  // found at run time (no build-machine path is compiled in, pb#177).
  toolkit::HostBuild host_build() const {
    std::error_code ec;
    for (auto dir = platform::exe_path().parent_path(); !dir.empty(); dir = dir.parent_path()) {
      if (std::filesystem::is_regular_file(dir / "CMakeCache.txt", ec)) return {.source_dir = {}, .build_dir = dir};
      if (dir == dir.parent_path()) break;
    }
    return {};
  }
  std::filesystem::path repo_root() const { return toolkit::find_repo_root(info.dir); }
  json current_toolkits(std::string_view busy_name = {}, std::string_view busy_state = {},
                        bool fetch_versions = false) {
    std::string bname(busy_name);
    std::string bstate(busy_state);
    if (bname.empty()) {
      std::lock_guard lock(toolkit_mutex);
      bname = busy_toolkit;
      bstate = busy_action;
    }
    const auto list = toolkit::list_toolkits(repo_root(), info.dir, fetch_versions);
    return json::parse(toolkit::toolkits_json(list, bname, bstate));
  }
  void emit_toolkits(std::string_view busy_name = {}, std::string_view busy_state = {}, bool fetch_versions = false) {
    emit({{"type", "toolkits.status"}, {"toolkits", current_toolkits(busy_name, busy_state, fetch_versions)}});
  }
  // The station as it shows: its objects made with their references resolved. Throws PageError.
  // `report`: also send what the variables come to (variables.values), for the UI.
  void show(const json& with_station, const json& with_variables, bool report = false) {
    for (const auto& m : page->show(with_station, with_live(with_variables), report)) emit(m);
  }
};

Session::Session(const Station& station, Send send, Remote remote, Live live)
    : Session(native_page(station), std::move(send), std::move(remote), std::move(live)) {}

Session::Session(std::unique_ptr<Page> page, Send send, Remote remote, Live live)
    : state_(std::make_unique<State>(std::move(page), std::move(send), std::move(remote), std::move(live))) {
  auto& s = *state_;
  const PageHello parts = s.page->hello();
  json hello = {{"type", "hello"},
                {"protocol", "paperboat/0"},
                {"engine", s.info.engine},
                {"version", PAPERBOAT_VERSION},
                {"server", server_id()},  // who it is, new each start: a page on another start's stops (simplicial#395)
                {"station", parts.station_view},
                {"run", settings_json(s.info.run)},
                {"flows", parts.flows}};  // the flow types a sheet may be (#9)
  const json toolkits = s.current_toolkits(/*busy_name=*/{}, /*busy_state=*/{}, /*fetch_versions=*/true);
  if (!toolkits.empty()) hello["toolkits"] = toolkits;
  if (const char* why = std::getenv(kNativeEnv); why && *why) hello["native"] = why;  // the run notch says it
  if (s.info.opened_folder) hello["workspace"] = true;  // the page says its folder (simplicial#412)
  s.emit(hello);
  s.emit(parts.catalog);
  try {
    s.show(s.station, s.variables, !s.variables.empty());  // checked at load: the starters resolve against the defaults
  } catch (const std::exception& err) {
    if (s.info.missing_imports.empty()) {
      s.log(say("simplicial.msg.show-station-failed", {{"why", err.what()}}));
    }
  }
  if (!s.variables.empty()) s.emit({{"type", "variables.load"}, {"variables", s.variables}});
  if (!s.station.is_null()) s.emit({{"type", "station.load"}, {"station", s.station}});
  // last: the starter is complete once it is here (the page opens a ?open= flow on it, #94)
  s.emit({{"type", "graph.load"}, {"graph", parts.graph}});
  if (!s.info.initial_psf.is_null() && s.info.initial_psf.is_object()) {
    s.emit({{"type", "psf.load"}, {"name", s.info.initial_psf_name}, {"psf", s.info.initial_psf}});
  }
}

void Session::toolkits_changed(const json& change) {
  state_->emit({{"type", "toolkits.status"}, {"toolkits", state_->current_toolkits()}, {"changed", change}});
}

void Session::engine_event(const json& event) { state_->emit({{"type", "engine.event"}, {"event", event}}); }

void Session::send_message(const json& message) { state_->emit(message); }

bool Session::on_own_thread() const {
  const auto me = std::this_thread::get_id();
  return state_->run.get_id() == me || state_->toolkit_task.get_id() == me || state_->flusher.get_id() == me ||
         state_->sender == me;
}

void Session::close() { state_->closed = true; }

Session::~Session() = default;

// The page's messages, one handler each: Session::on_message picks it by type. They run on the socket thread. A
// struct of their own, not State's members, so what a handler copies out of the state under its lock (`station`,
// `variables`) keeps its name.
struct Session::State::Messages {
  State& state;
  void graph_run(const json& msg);
  void station_set(const json& msg);
  void variables_set(const json& msg);
  void analysis_request(const json& msg);
  void workspace(const json& msg);
  void run_cancel(const json& msg);
  void run_speed(const json& msg);
  void input(const json& msg);
  void station_restart(const json& msg);
  void toolkit_change(const json& msg);
  void toolkit_versions(const json& msg);
  void engine_machine(const json& msg);
};

// A message that isn't what it says (a field of the wrong type) is refused, never fatal: an exception
// that leaves this callback ends the station.
void Session::State::Messages::graph_run(const json& msg) {
  auto& s = state;
  const std::string type = msg.value("type", "");
  const bool shared = std::getenv("PAPERBOAT_STATION_TOKEN") != nullptr;
  if (shared && s.live_run.load() != 0) return;  // the existing Run control is now Stop
  if (!s.info.missing_imports.empty()) {
    std::string missing;
    for (const auto& m : s.info.missing_imports) missing += (missing.empty() ? "" : ", ") + m;
    s.log(say("simplicial.msg.missing-toolkits", {{"toolkits", missing}}));
    s.emit({{"type", "run.finished"}, {"run", "run-" + std::to_string(s.runs + 1)}, {"status", "failed"}});
    return;
  }
  json run_station, run_variables;
  {
    std::lock_guard lock(s.mutex);
    if (msg.contains("station")) s.station = msg.at("station");
    if (msg.contains("variables")) s.variables = msg.at("variables");
    run_station = s.station;
    run_variables = s.variables;
    s.pressed.clear();  // presses from before this run don't count
    s.tuned.reset();  // nor changes to the variables from before it
    s.speed.reset();  // nor a speed asked of an earlier run
  }
  run_variables = s.with_live(run_variables);  // the run takes Julix's values as they are now
  const int number = ++s.runs;
  const std::string id = "run-" + std::to_string(number);
  auto tune_now = [&s]() -> std::optional<json> {
    std::optional<json> tuned;
    {
      std::lock_guard lock(s.mutex);
      tuned = std::exchange(s.tuned, std::nullopt);
    }
    if (tuned) tuned = s.with_live(*tuned);
    return tuned;
  };
  auto speed_now = [&s]() -> std::optional<double> {
    std::lock_guard lock(s.mutex);
    return std::exchange(s.speed, std::nullopt);
  };
  s.live_run = number;
  auto keys_now = [&s] {
    std::lock_guard lock(s.mutex);
    auto down = s.keys;
    down.merge(s.pressed);
    s.pressed.clear();
    return down;
  };
  // Stop and join the previous run before starting this one. A new jthread starts as soon as it
  // is constructed, while the old one may still be emitting or pruning the cache.
  if (s.run.joinable()) {
    s.run.request_stop();
    s.run.join();
  }
  // A record of this run (#277), when the CLI asked for one.
  std::optional<RunRecord> record;
  if (auto meta = record_meta_from_env()) {
    json tools = json::array();
    try {
      tools = s.current_toolkits();
    } catch (...) {
      // the record is still worth keeping without the toolkit list
    }
    json request = {{"graph", msg.value("graph", json::object())},
                    {"variables", run_variables},
                    {"settings", msg.value("settings", json::object())}};
    if (!run_station.is_null()) request["station"] = run_station;
    try {  // what the run goes with: the station's defaults, and graph.run's overrides
      request["settings"] = settings_json(with_overrides(s.info.run, msg.value("settings", json())));
    } catch (...) {
      // an invalid setting fails the run; the record still says what was asked
    }
    record.emplace(std::move(*meta), s.info.engine, std::move(request), std::move(tools));
  }
  // Its results (simplicial#465): every run spools them in the engine's cache, the last few kept.
  std::shared_ptr<RunResults> run_results;
  try {
    ResultsStart start{.run = id,
                       .engine = s.info.engine,
                       .station_dir = s.info.dir,
                       .graph = msg.value("graph", json::object()),
                       .station = run_station,
                       .variables = run_variables,
                       .toolkit_root = s.repo_root(),
                       .module = station_module_path(),
                       // computed by a station's module (a page that never rebuilds: Paperboat's station host), with
                       // nothing from a live client
                       .guaranteed = !s.info.rebuilds && (!s.live || s.live().empty())};
    try {
      start.settings = settings_json(with_overrides(s.info.run, msg.value("settings", json())));
    } catch (...) {
      start.settings = msg.value("settings", json::object());  // an invalid setting fails the run, said by it
    }
    try {
      start.toolkits = s.current_toolkits();
    } catch (...) {
      // its results are still worth keeping without the toolkits
    }
    if (const json graph = s.graph_with_flow_folder(msg); graph.is_object() && graph.contains("flow_dir"))
      start.flow_dir = graph.value("flow_dir", "");
    run_results = std::make_shared<RunResults>(std::move(start));
  } catch (const std::exception& err) {
    s.log("warn", std::string("this run's results are not kept: ") + err.what());
  }
  {
    std::lock_guard lock(s.mutex);
    s.results = run_results;
  }
  auto turn = shared ? std::make_unique<SharedTurn>() : nullptr;
  if (turn && turn->queued) s.emit({{"type", "run.queued"}, {"run", id}});
  s.run = std::jthread([&s, id, number, turn = std::move(turn), graph = s.graph_with_flow_folder(msg),
                        station = run_station, variables = run_variables, keys_now, tune_now, speed_now,
                        settings = msg.value("settings", json()), record = std::move(record), results = run_results,
                        opened = s.opened()](std::stop_token stop) mutable {
    if (turn && !turn->wait(stop)) {
      int mine = number;
      s.live_run.compare_exchange_strong(mine, 0);
      s.emit({{"type", "run.finished"}, {"run", id}, {"status", "cancelled"}});
      return;
    }
    std::optional<toolkit::OpenedFolder> reads;  // its blocks' WebAssembly plugins read the page's folder, if any
    if (opened) reads.emplace(*opened);
    bool results_said = false;
    auto emit = [&s, number, &record, &results, &results_said](const json& m) {
      if (m.value("type", "") == "variables.patch") {  // a block set variables (#166): later runs start from them
        std::lock_guard lock(s.mutex);
        for (json* list : {&s.variables, s.tuned ? &*s.tuned : nullptr}) {
          if (!list || !list->is_array()) continue;
          for (auto& v : *list)
            if (const auto it = m.at("values").find(v.value("name", std::string{}));
                it != m.at("values").end() && !v.contains("expr"))
              v["value"] = *it;
        }
      }
      if (record) {
        try {
          record->add(m);
        } catch (const std::exception& err) {
          s.log(say("simplicial.msg.run-record-failed", {{"why", err.what()}}));
          record.reset();  // one error, not one per message
        }
      }
      if (results) {
        results->add(m);
        if (!results->error().empty() && !results_said) {
          results_said = true;
          s.log("warn", "this run's results are not kept: " + results->error());
        }
      }
      if (m.value("type", "") == "run.finished") {  // before the UI hears it: its next edit is not a tuning
        int mine = number;
        s.live_run.compare_exchange_strong(mine, 0);  // not if a newer run has started meanwhile
        if (results && results->finished()) {  // where its results are kept, for Save results… (simplicial#466)
          json said = m;
          said["results"] = results->summary();
          s.emit(said);
          return;
        }
      }
      s.emit(m);
    };
    // its samples to its results as they are, and to the page as `signal` messages
    const Records sink = results ? Records([sample = results->records(),
                                            as_messages = as_signal_messages(emit)](std::span<const Sample> samples) {
      sample(samples);
      as_messages(samples);
    })
                                 : Records(nullptr);
    const LiveRun live{
        .keys = keys_now,
        .tune = tune_now,
        .speed = speed_now,
        .paced = true,
        .report_source = results ? std::function<void(const RunDataSource&)>(
                                       [results](const RunDataSource& source) { results->add_source(source); })
                                 : nullptr};
    s.page->run(id, graph, station, variables, settings, emit, sink, live, stop);
  });
}

void Session::State::Messages::station_set(const json& msg) {
  auto& s = state;
  // An edit on the Station page: check it, keep it, and show it.
  try {
    const json edited = msg.at("station");
    json kept;
    {
      std::lock_guard lock(s.mutex);
      kept = s.variables;
    }
    s.show(edited, kept);
    std::lock_guard lock(s.mutex);
    s.station = edited;
  } catch (const std::exception& err) {
    s.log(say("simplicial.msg.invalid-station", {{"why", err.what()}}));
  }
}

void Session::State::Messages::variables_set(const json& msg) {
  auto& s = state;
  const std::string type = msg.value("type", "");
  // Another client's live variables (Julix; Squero MX before it): share them through the server, not
  // this session's flow. They are read-only in the Variables card.
  if (const std::string source = msg.value("source", ""); !source.empty()) {
    if (s.remote) s.remote(msg.value("variables", json::array()), source);
    return;
  }
  // The variables changed (#36): check them, keep them, and show the station they shape.
  try {
    const json edited = msg.at("variables");
    if (s.live_run != 0) {
      // During a run (#75): the run owns the scene, so it isn't shown again. Keep the list for
      // the next run and hand it to this one, which takes the tunable variables' values.
      s.emit({{"type", "variables.values"}, {"values", s.page->values(s.with_live(edited))}});
      std::lock_guard lock(s.mutex);
      s.variables = edited;
      s.tuned = edited;
      if (s.results) s.results->live_input();  // tuned during the run: its results aren't guaranteed
      return;
    }
    json kept;
    {
      std::lock_guard lock(s.mutex);
      kept = s.station;
    }
    s.show(kept, edited, true);
    std::lock_guard lock(s.mutex);
    s.variables = edited;
  } catch (const PageError& err) {
    if (err.kind == PageError::Kind::variables)
      s.emit({{"type", "variables.values"}, {"values", json::object()}, {"error", err.what()}, {"at", err.where}});
    s.log(say("simplicial.msg.invalid-variables", {{"why", err.what()}}));
  } catch (const std::exception& err) {
    s.log(say("simplicial.msg.invalid-variables", {{"why", err.what()}}));
  }
}

void Session::State::Messages::analysis_request(const json& msg) {
  auto& s = state;
  // Linear algebra on a handful of blocks: answered here, between socket messages.
  // ponytail: on the socket thread; a worker per request if an analysis gets slow.
  json kept_station, kept_variables;
  {
    std::lock_guard lock(s.mutex);
    kept_station = s.station;
    kept_variables = s.variables;
  }
  std::optional<toolkit::OpenedFolder> reads;  // as a run's blocks do
  if (const auto opened = s.opened()) reads.emplace(*opened);
  json request = msg;
  request["graph"] = s.graph_with_flow_folder(msg);
  s.emit(s.page->analyse(request, kept_station, s.with_live(kept_variables)));
}

void Session::State::Messages::workspace(const json& msg) {
  auto& s = state;
  // The folder the page has open (simplicial#412): the next run's WebAssembly plugins read it, read-only, in the
  // scratchpad. None, or one that isn't a folder here: they read nothing.
  if (s.info.opened_folder) {
    const json named = msg.value("folder", json());
    const std::string given = named.is_string() ? named.get<std::string>() : std::string();
    std::error_code ec;
    const std::filesystem::path path = given;
    std::lock_guard lock(s.mutex);
    s.folder = path.is_absolute() && std::filesystem::is_directory(path, ec) ? path.lexically_normal()
                                                                             : std::filesystem::path();
  }
}

void Session::State::Messages::run_cancel(const json& /*msg*/) {
  auto& s = state;
  s.run.request_stop();
}

void Session::State::Messages::run_speed(const json& msg) {
  auto& s = state;
  // The speed changed during a run (#219): the run takes it at its next frame and answers with
  // a run.speed of its own. Between runs there is nothing to change (the next graph.run brings
  // its speed): ignored, as a change that crossed the run's end on the wire.
  double asked = 0;
  try {
    asked = checked_speed(msg.contains("speed") ? msg.at("speed") : json());
  } catch (const std::invalid_argument& err) {
    s.log(say("simplicial.msg.request", {{"why", std::string("run.speed: ") + err.what()}}));
    return;
  }
  if (s.live_run == 0) return;
  std::lock_guard lock(s.mutex);
  s.speed = asked;
}

// read by Key and Switch blocks
void Session::State::Messages::input(const json& msg) {
  auto& s = state;
  const std::string key = msg.value("key", "");
  std::lock_guard lock(s.mutex);
  if (s.results && s.live_run != 0) s.results->live_input();  // a key fed the run: its results aren't guaranteed
  if (msg.value("down", false)) {
    s.keys.insert(key);
    s.pressed.insert(key);
  } else {
    s.keys.erase(key);
  }
}

void Session::State::Messages::station_restart(const json& /*msg*/) {
  auto& s = state;
  s.log("info", "restarting station…");
  const auto dir = s.info.rebuilds ? s.info.dir : std::filesystem::path();  // a station host's page only relaunches
  std::thread([dir] {
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    if (!dir.empty() && std::filesystem::is_regular_file(dir / "CMakeLists.txt")) {
      std::string err;
      StationManager::ensure_built(dir, false, false, &err);
    }
    restart_process();
  }).detach();
}

void Session::State::Messages::toolkit_change(const json& msg) {
  auto& s = state;
  const std::string type = msg.value("type", "");
  const std::string name = msg.value("name", "");
  const std::string version = msg.value("version", "");
  if (name.empty()) {
    s.log(say("simplicial.msg.request", {{"why", type + ": toolkit name is required"}}));
    return;
  }
  const std::string busy = type == "toolkit.install" ? "installing" : "uninstalling";
  {
    std::lock_guard lock(s.toolkit_mutex);
    s.busy_toolkit = name;
    s.busy_action = busy;
  }
  s.toolkit_task = std::jthread([&s, type, name, version, busy]() {
    s.emit_toolkits();
    auto logger = [&s](std::string_view level, std::string_view line) { s.log(std::string(level), std::string(line)); };
    toolkit::ToolkitResult res;
    if (type == "toolkit.install") res = toolkit::install_toolkit(name, version, s.repo_root(), s.host_build(), logger);
    else res = toolkit::uninstall_toolkit(name, s.repo_root(), s.host_build(), logger);
    if (!res.ok) s.log(say("simplicial.msg.toolkit-failed", {{"why", res.message}}));
    {
      std::lock_guard lock(s.toolkit_mutex);
      s.busy_toolkit.clear();
      s.busy_action.clear();
    }
    s.emit_toolkits();
  });
}

// `engine.machine`: Podman's virtual machine made, on the user's key (never otherwise): `paperboat runtime machine init`
// on a thread of its own, each line it prints sent back as a `machine.progress`, and at its end a `machine.done`.
void Session::State::Messages::engine_machine(const json& /*msg*/) {
  auto& s = state;
  const auto say_event = [&s](json event) { s.emit({{"type", "engine.event"}, {"event", std::move(event)}}); };
  {
    std::lock_guard lock(s.toolkit_mutex);
    if (s.machine_task.joinable() && s.making_machine) return;  // one at a time: its lines are coming
    s.making_machine = true;
  }
  s.machine_task = std::jthread([&s, say_event](std::stop_token stop) {
    const std::filesystem::path cli = StationManager::paperboat_cli();
    std::string last_error;
    int code = 127;
    if (!cli.empty()) {
      code = ProcessRunner::run_stream(
          {cli.string(), "runtime", "machine", "init"}, {}, {},
          [&](std::string_view, std::string_view line) {
            if (line.empty()) return;
            last_error = std::string(line);
            say_event({{"event", "machine.progress"}, {"line", std::string(line)}});
          },
          stop, /*background=*/true);
    }
    json done = {{"event", "machine.done"}, {"ok", code == 0}};
    if (code != 0)
      done["error"] = cli.empty()          ? "paperboat isn't installed, or isn't on the PATH (PAPERBOAT_BIN)"
                      : last_error.empty() ? "paperboat runtime machine init failed (exit " + std::to_string(code) + ")"
                                           : last_error;
    {
      std::lock_guard lock(s.toolkit_mutex);
      s.making_machine = false;
    }
    say_event(done);
  });
}

void Session::State::Messages::toolkit_versions(const json& /*msg*/) {
  auto& s = state;
  std::thread([&s]() { s.emit_toolkits(/*busy_name=*/{}, /*busy_state=*/{}, /*fetch_versions=*/true); }).detach();
}

void Session::on_message(const std::string& text) try {
  using Handler = void (State::Messages::*)(const json&);
  static const std::unordered_map<std::string_view, Handler> handlers = {
      {"graph.run", &State::Messages::graph_run},
      {"station.set", &State::Messages::station_set},
      {"variables.set", &State::Messages::variables_set},
      {"analysis.request", &State::Messages::analysis_request},
      {"workspace", &State::Messages::workspace},
      {"run.cancel", &State::Messages::run_cancel},
      {"run.speed", &State::Messages::run_speed},
      {"input", &State::Messages::input},
      {"station.restart", &State::Messages::station_restart},
      {"toolkit.install", &State::Messages::toolkit_change},
      {"toolkit.uninstall", &State::Messages::toolkit_change},
      {"toolkit.versions", &State::Messages::toolkit_versions},
      {"engine.machine", &State::Messages::engine_machine},
  };
  const json msg = json::parse(text, nullptr, /*allow_exceptions=*/false);
  const std::string type = msg.is_object() ? msg.value("type", "") : "";
  if (const auto it = handlers.find(type); it != handlers.end()) (State::Messages{*state_}.*it->second)(msg);
  else state_->log("warn", "unknown message: " + type);
} catch (const std::exception& err) {
  state_->log(say("simplicial.msg.bad-message", {{"why", err.what()}}));
}

json load_json(const std::filesystem::path& path) {
  std::ifstream in(path);
  if (!in) throw std::runtime_error("cannot open " + path.string());
  return json::parse(in);
}

int port_arg(int argc, char** argv, int fallback) {
  for (int i = 1; i + 1 < argc; ++i) {
    if (std::string(argv[i]) == "--port") return std::stoi(argv[i + 1]);
  }
  return fallback;
}

}  // namespace paperboat::core
