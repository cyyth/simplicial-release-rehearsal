#pragma once

// A run's results (simplicial#465, the results format's stage 10): every run spools them as it goes, a results file
// (paperboat::pbr, Paperboat's docs/pbr/results.md) in the folder form in the engine's cache, the last kKeptRuns
// kept; `paperboat run <flow> --results <file>` and `open --run --results` also get it zipped at <file>.
//
//   RunResults results(start);                        // the folder .<name>.writing/ in results_spool_dir()
//   page.run(..., emit_and(results.add), results.records(), ...);
//   // run.finished: the folder complete, renamed to <name>, and zipped to start.target when one is given
//
// What it holds: a table per time base from the run's samples (the Records sink: series sampled together share a
// table, as JulixBase's save_results groups a flow run's, every sample as it came, nothing thinned), events.csv (the
// stop, a block's state), parameters.csv (the flow's variables, its blocks' params, the station's props, the run's
// settings), log.csv (the run's messages), [[seed]] (run.seeds), [[component]] (the toolkits and the station's module,
// with versions and hashes), [environment], and sources/ (the .psf and the station's text files, the module by its
// hash only).

#include <cstddef>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>

#include "paperboat/core/sample.hpp"

namespace paperboat::core {

struct RunDataSource;

inline constexpr std::size_t kKeptRuns = 3;  // the runs a cache keeps: older ones go as a new one starts

// Where runs spool: <PAPERBOAT_HOME>/cache/simplicial/runs.
std::filesystem::path results_spool_dir();
// PAPERBOAT_RESULTS, the file `--results` asks for (absolute), when the CLI gave one.
std::optional<std::filesystem::path> results_target_from_env();
// The station's module, as a run reports it in [[component]]: the --module this process was started with (Paperboat's
// station host), else this program (a station's own process).
std::filesystem::path station_module_path();

// What a run's results start from: what the run was given, and what made it.
struct ResultsStart {
  std::string run = {};                    // its id, run-1
  std::string engine = {};                 // the station's name (hello's engine)
  std::filesystem::path station_dir = {};  // its folder (the descriptor's); "": none known
  std::filesystem::path flow = {};         // the .psf it came from; "": none (a flow from the page)
  std::filesystem::path flow_dir = {};     // a flow from the page: its saved file's folder, its data named from it
  json graph = json::object();        // the flow, as graph.run gives it
  json station = nullptr;             // the station's objects
  json variables = json::array();     // the variables it runs with
  json settings = json::object();     // its settings, the defaults written out (settings_json)
  json toolkits = json::array();      // toolkits_json's list, as hello's toolkits; [] when not listed
  std::filesystem::path toolkit_root = {};  // the repository root the toolkits are under (toolkit::toolkit_dir)
  std::filesystem::path module = {};        // the station's module, hashed in [[component]]; "": none
  bool guaranteed = false;  // computed by a station module, nothing live fed it: the bit-identity guarantee
  std::filesystem::path target = {};  // --results: the .pbr written at the end too; "": none
  std::filesystem::path spool = results_spool_dir();  // tests point it elsewhere
};

// One run's results, as it goes. Takes every message the run emits (add) and its samples (records()); a run that sends
// its samples as `signal` messages instead (a page given no sink) is read from those. Never throws past its
// constructor: a write that fails is said once (error()) and the run goes on without results.
class RunResults {
 public:
  explicit RunResults(ResultsStart start);  // throws when the spool can't be started
  ~RunResults();  // not finished: the folder stays as it is, as a crash leaves it
  RunResults(const RunResults&) = delete;
  RunResults& operator=(const RunResults&) = delete;

  Records records();  // the run's samples
  void add(const json& message);  // a message of the run's; run.finished ends the results
  void add_source(const RunDataSource& source);  // the file, byte count and hash of the bytes the host consumed
  void live_input();  // something live fed the run (a key, a tuned or live variable): not guaranteed

  bool finished() const;
  // Once finished, what run.finished tells the page of them (Save results…, simplicial#466): {spool (the folder's name
  // in the spool, what /__paperboat/results/save takes), guaranteed, tables, signals}.
  json summary() const;
  const std::filesystem::path& folder() const;  // the spool's folder (its .writing name until finished)
  const std::string& error() const;  // why the results stopped, "" when they didn't

 private:
  struct State;
  std::unique_ptr<State> state_;
};

}  // namespace paperboat::core
