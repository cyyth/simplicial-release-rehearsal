#pragma once

// What the Station page asks of a station (paperboat#301): the part of a session that computes. A Session (server.hpp)
// keeps the protocol's state and transport (the station and variables the page set, the live client's variables, the
// batching of samples, run records, toolkits) and asks its Page for everything else: the handshake's catalog and
// starters, the scene a station shows, the values its variables come to, an analysis, and runs. A station's own
// process answers natively (native_page); Paperboat's station host answers from the station's module (station ABI 2,
// paperboat/system.h), where every number is computed in WebAssembly.

#include <filesystem>
#include <memory>
#include <optional>
#include <stdexcept>
#include <stop_token>
#include <string>
#include <vector>

#include "paperboat/core/run.hpp"
#include "paperboat/core/sample.hpp"

namespace paperboat::core {

// `vars` (name, text) set over the variable list `list`, each value read as its variable's type. Throws
// std::invalid_argument.
json set_variables(json list, const std::vector<std::pair<std::string, std::string>>& vars);
// The descriptor's default variables with `vars` set over them, as set_variables.
json with_vars(const toolkit::Catalog& catalog, const std::vector<std::pair<std::string, std::string>>& vars);

// What a flow file (`--psf`) runs headless (#253), read as the page reads it: its flow, the
// station's objects and variables, and its run settings (null: none). Format 1 applies its
// `overrides` to the catalog's starter (variables, then removed, changed and added objects)
// and adds the flow's own variables; format 0 takes its full copies. An override that no
// longer fits (a variable, object, prop or link the station hasn't) is left out and said in
// `misfits`. Throws std::invalid_argument for a newer format.
struct FlowStart {
  json graph;
  json station;
  json variables;
  json run = nullptr;
  std::vector<std::string> misfits = {};
};
FlowStart flow_start(const toolkit::Catalog& catalog, const json& psf);

// What a session and the server know of the station without computing anything: from its descriptor and main().
struct PageInfo {
  std::string engine;    // the name in `hello`
  std::string domain;    // the catalog's domain
  std::filesystem::path dir;   // the descriptor's folder
  std::string station_page;    // the catalog's own Station page ("": none), a file under dir
  RunSettings run;             // the station's run settings
  std::vector<std::string> missing_imports;  // toolkits the descriptor imports that aren't here
  json station = nullptr;      // the starter station (null: none)
  json variables = json::array();  // the default variables
  json initial_psf = nullptr;       // a flow file the process was started with (--psf), sent whole in psf.load
  std::string initial_psf_name;
  // station.restart builds the station's program again first (its CMakeLists.txt in dir) before it relaunches. A
  // station host's page (Paperboat's paperboat-station) leaves it false: its restart only relaunches, as its module
  // is built in Paperboat's build image, never by the host's compiler.
  bool rebuilds = true;
  // Its toolkits' WebAssembly plugins read the folder the page has open (the page's `workspace` message), and nothing
  // else: the scratchpad's (simplicial#412). A station's own process gives them the station's folder instead.
  bool opened_folder = false;
};

// The handshake's parts a session can't make itself: hello's station view and flows, the catalog message, the
// starter graph (graph.load's).
struct PageHello {
  json station_view;
  json flows;
  json catalog;
  json graph;
};

// What a station.set or variables.set shows: the messages to send (variables.values when asked, then the scene).
// Throws PageError when the station or the variables don't resolve.
struct PageError : std::runtime_error {
  enum class Kind { variables, station };
  Kind kind;
  json where;  // a variables error's place (VariableError::where), else null
  PageError(Kind k, const std::string& what, json at = nullptr)
      : std::runtime_error(what), kind(k), where(std::move(at)) {}
};

// What a live run reads from its page as it goes: the keys held down, a changed variables list, a new speed. Each is
// asked between steps or frames, as run() does (run.hpp).
struct LiveRun {
  KeysNow keys = nullptr;
  VariablesNow tune = nullptr;
  SpeedNow speed = nullptr;
  bool paced = true;  // false: never paced in real time, whatever the settings (a headless --run)
  // Optional host callback: report metadata from the bytes consumed by this run, before run() returns. The callback
  // copies only the metadata; the host retains no pointer and the results writer does not reopen the source file.
  std::function<void(const RunDataSource&)> report_source = nullptr;
};

class Page {
 public:
  virtual ~Page() = default;
  // Host path of the flow passed with --psf. Never part of the saved graph or the descriptor.
  std::filesystem::path initial_flow;
  virtual const PageInfo& info() const = 0;
  virtual PageHello hello() = 0;
  // The station as it shows, shaped by `variables` (the live client's already in them): its scene message, after a
  // variables.values when `report`. Throws PageError.
  virtual std::vector<json> show(const json& station, const json& variables, bool report) = 0;
  // What `variables` come to: variables.values' values. Throws PageError (variables).
  virtual json values(const json& variables) = 0;
  // analysis.request's answer (analyse(), run.hpp).
  virtual json analyse(const json& request, const json& station, const json& variables) = 0;
  // A flow file's start (flow_start(), above).
  virtual FlowStart flow_start(const json& psf) = 0;
  // A run, as run() (run.hpp) with `settings` over the station's: every message through `emit`, every sample through
  // `records` (null: as `signal` messages through emit), live inputs from `live`. Returns its status.
  // A session calls run() on a thread of its own, one run at a time (it stops and joins one before the next), and goes
  // on calling show(), values(), analyse() and flow_start() on its socket's thread while the run goes: a Page answers
  // those during a run (Paperboat's station host gives a run its own module instance).
  virtual std::string run(const std::string& id, const json& graph, const json& station, const json& variables,
                          const json& settings, const Emit& emit, const Records& records, const LiveRun& live,
                          const std::stop_token& stop) = 0;
  // ABI 3 modules may have page-scoped data staged by pb_page_data. Existing Page implementations keep the original
  // run() override contract; pages that execute the native run core override this extension to consume that batch.
  virtual std::string run_with_data(const std::string& id, const json& graph, const json& station,
                                    const json& variables, const json& settings, const Emit& emit,
                                    const Records& records, const LiveRun& live, const std::stop_token& stop,
                                    std::vector<SeriesInput> series);
};

// A station's own page: everything computed here, by the station's code in this process. One per session: it keeps
// the runs' cache (cache.hpp).
std::unique_ptr<Page> native_page(const Station& station);

}  // namespace paperboat::core
