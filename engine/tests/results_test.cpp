// A run's results (simplicial#465): what every run spools, read back by the engine's own reader (paperboat::pbr).

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <paperboat/pbr/results.hpp>

#include "paperboat/core/results.hpp"
#include "paperboat/core/run.hpp"
#include "paperboat/core/server.hpp"
#include "rig.hpp"

namespace core = paperboat::core;
namespace pbr = paperboat::pbr;
namespace fs = std::filesystem;
using core::json;
using Catch::Matchers::ContainsSubstring;

namespace {

fs::path fresh_dir(const std::string& name) {
  const fs::path dir = fs::temp_directory_path() / name;
  std::error_code ec;
  fs::remove_all(dir, ec);
  fs::create_directories(dir);
  return dir;
}

void write(const fs::path& path, const std::string& text) {
  fs::create_directories(path.parent_path());
  std::ofstream(path, std::ios::binary) << text;
}

bool same_bits(double a, double b) {
  std::uint64_t x = 0, y = 0;
  std::memcpy(&x, &a, sizeof x);
  std::memcpy(&y, &b, sizeof y);
  return x == y;
}

// The rig's PD loop, its slider on two Graphs, and a Random Number (seeded with `seed`) on a Scope's a
json random_flow(double seed) {
  json graph = json::parse(rig::catalog().graph);
  graph["nodes"].push_back({{"id", "noise"}, {"type", "random_number"}, {"params", {{"seed", seed}}}});
  graph["nodes"].push_back({{"id", "scope-n"}, {"type", "scope"}, {"params", json::object()}});
  graph["edges"].push_back({{"from", {"noise", "y"}}, {"to", {"scope-n", "a"}}});
  return graph;
}

struct Ran {
  fs::path folder;
  std::map<std::string, std::vector<std::pair<double, double>>> samples;  // what the run sampled, by series
  std::string status;
};

// A run of `graph` on the rig, its results spooled in `spool` (and zipped at `target`)
Ran run_into(const fs::path& spool, const json& graph, const fs::path& station_dir = {}, const fs::path& flow = {},
             const fs::path& target = {},
             const json& variables = json::array({{{"name", "gain"}, {"type", "number"}, {"value", 2.5}}})) {
  const core::Station cfg{
      .engine = "rig", .catalog = &rig::catalog(), .run = {.dt = 0.01, .duration = 1.0, .real_time = false}};
  const json station = json::parse(rig::catalog().station);
  core::ResultsStart start{.run = "run-1",
                           .engine = "rig",
                           .station_dir = station_dir,
                           .flow = flow,
                           .graph = graph,
                           .station = station,
                           .variables = variables,
                           .settings = core::settings_json(cfg.run),
                           .guaranteed = true,
                           .target = target,
                           .spool = spool};
  core::RunResults results(std::move(start));
  Ran ran;
  const auto sink = results.records();
  const core::Records records = [&](std::span<const core::Sample> samples) {
    for (const auto& s : samples)
      if (const double* v = std::get_if<double>(&s.v))
        ran.samples[s.port.empty() ? std::string(s.node) : std::string(s.node) + "." + std::string(s.port)]
            .emplace_back(s.t, *v);
    sink(samples);
  };
  ran.status = core::run(
      "run-1", graph, station, cfg, [&](const json& m) { results.add(m); }, nullptr, {}, nullptr, variables, nullptr,
      nullptr, nullptr, records);
  REQUIRE(results.error().empty());
  REQUIRE(results.finished());
  ran.folder = results.folder();
  return ran;
}

std::string part_hash(const pbr::Results& r, const std::string& path) {
  const auto it = r.container.parts.find(path);
  return it == r.container.parts.end() ? std::string() : it->second.entry.string_or("sha256");
}

std::optional<std::int64_t> seed_of(const pbr::Results& r, const std::string& node) {
  if (const auto* seeds = r.manifest().find("seed"))
    for (const auto& s : seeds->items())
      if (s.string_or("path") == node + ".seed") return s.at("value").as_int();
  return std::nullopt;
}

const pbr::Value* data_source(const pbr::Results& r, const std::string& path) {
  if (const auto* sources = r.manifest().find("source"))
    for (const auto& source : sources->items())
      if (source.string_or("path") == path && source.string_or("role") == "data") return &source;
  return nullptr;
}

}  // namespace

TEST_CASE("host-reported input metadata is kept from the bytes used by each run") {
  const fs::path dir = fresh_dir("paperboat_results_data_sources");
  const fs::path spool = dir / "spool";
  const fs::path first_target = dir / "first.pbr";
  const fs::path second_target = dir / "second.pbr";
  const std::string consumed = "series bytes as read by the host";
  const fs::path changed_file = dir / "inputs" / "series.pbr";
  write(changed_file, consumed);
  const core::RunDataSource first_source{
      .file = changed_file, .bytes = consumed.size(), .sha256 = "sha256:" + pbr::sha256_hex(consumed)};
  fs::remove(changed_file);  // the source may change after the host reads it

  {
    core::RunResults first({.run = "run-1", .engine = "rig", .target = first_target, .spool = spool});
    const core::LiveRun context{.report_source = [&](const core::RunDataSource& source) { first.add_source(source); }};
    REQUIRE(context.report_source);
    context.report_source(first_source);
    context.report_source(first_source);  // two blocks read the same input
    first.add({{"type", "run.finished"}, {"run", "run-1"}, {"status", "failed"}});
    REQUIRE(first.error().empty());
    REQUIRE(first.finished());
  }
  const auto failed = pbr::Results::open(first_target);
  CHECK(failed.manifest().at("results").at("run").at("status").as_string() == "failed");
  const auto* kept = data_source(failed, "inputs/series.pbr");
  REQUIRE(kept);
  CHECK(kept->at("bytes").as_int() == static_cast<std::int64_t>(consumed.size()));
  CHECK(kept->at("sha256").as_string() == first_source.sha256);
  CHECK_FALSE(kept->contains("copied"));
  CHECK_FALSE(failed.container.has("sources/inputs/series.pbr"));
  const auto* sources = failed.manifest().find("source");
  REQUIRE(sources);
  CHECK(std::ranges::count_if(sources->items(),
                              [](const pbr::Value& source) { return source.string_or("role") == "data"; }) == 1);

  {
    const std::string next_bytes = "different input for the next run";
    core::RunResults second({.run = "run-2", .engine = "rig", .target = second_target, .spool = spool});
    const core::LiveRun context{.report_source = [&](const core::RunDataSource& source) { second.add_source(source); }};
    context.report_source(
        {.file = dir.parent_path() / "elsewhere" / "next.pbr",  // outside the results' folder: its name only
         .bytes = next_bytes.size(),
         .sha256 = "sha256:" + pbr::sha256_hex(next_bytes)});
    second.add({{"type", "run.finished"}, {"run", "run-2"}, {"status", "cancelled"}});
    REQUIRE(second.error().empty());
    REQUIRE(second.finished());
  }
  const auto cancelled = pbr::Results::open(second_target);
  CHECK(cancelled.manifest().at("results").at("run").at("status").as_string() == "stopped");
  REQUIRE(data_source(cancelled, "next.pbr"));
  CHECK_FALSE(data_source(cancelled, "inputs/series.pbr"));  // a consecutive run has its own source list
  CHECK(data_source(failed, "inputs/series.pbr")->at("sha256").as_string() == first_source.sha256);
  fs::remove_all(dir);
}

TEST_CASE("a run spools its results: every sample in a table per time base, and what made the run (#465)") {
  const fs::path spool = fresh_dir("paperboat_results_spool");
  const fs::path station_dir = fresh_dir("paperboat_results_station");
  write(station_dir / "station.toml", "[station]\nname = \"rig\"\n");
  write(station_dir / "descriptor.toml", "domain = \"rig\"\n");
  write(station_dir / "domain" / "rig.cpp", "// the rig\n");
  write(station_dir / "build" / "rig.o", "never copied");
  write(station_dir / "picture.bin", std::string("\x89PNG\0\0", 6));
  const fs::path flow = station_dir.parent_path() / "paperboat_results_flow" / "rig.psf";
  write(flow, "{\"paperboat\": 1}\n");

  const Ran ran = run_into(spool, random_flow(7), station_dir, flow);
  REQUIRE(ran.status == "done");
  const auto r = pbr::Results::open(ran.folder);
  CHECK(r.container.form == "folder");
  CHECK(r.container.state == "complete");
  for (const auto& [part, state] : r.check()) CHECK(state == "ok");
  CHECK(r.unknown().empty());

  const auto& m = r.manifest();
  CHECK(m.at("origin").at("app").as_string() == "simplicial");
  CHECK(m.at("environment").contains("os"));
  CHECK(m.at("results").at("model").as_string() == "rig");
  CHECK(m.at("results").at("guaranteed").as_bool());
  CHECK(m.at("results").at("run").at("status").as_string() == "finished");
  CHECK(m.at("results").at("solver").at("name").as_string() == "rk4");
  CHECK(m.at("results").at("solver").at("dt").as_double() == 0.01);

  // one time base: the Graphs and the Scope sample every pass, so one table, its columns by id
  REQUIRE(r.tables.size() == 1);
  CHECK(r.tables.front()->string_or("id") == "main");
  const auto columns = r.columns("main");
  std::vector<std::string> ids;
  for (const auto& c : columns) ids.push_back(c.id);
  CHECK(ids == std::vector<std::string>{"t", "graph-v", "graph-x", "scope-n.a"});
  // every sample as it was, bit for bit
  for (const auto& [id, samples] : ran.samples) {
    const auto s = r.series(id);
    REQUIRE(s.t.size() == samples.size());
    bool same = true;
    for (std::size_t i = 0; i < samples.size(); ++i)
      same = same && same_bits(s.t[i], samples[i].first) &&
             same_bits(std::get<double>(s.value[i].at(0)), samples[i].second);
    CHECK(same);
  }

  // what made it
  CHECK(seed_of(r, "noise") == 7);
  const auto params = r.parameters();
  const auto has = [&](const std::string& kind, const std::string& path) {
    return std::ranges::any_of(params, [&](const pbr::Parameter& p) { return p.kind == kind && p.path == path; });
  };
  CHECK(has("variable", "gain"));
  CHECK(has("parameter", "pid-x.kp"));
  CHECK(has("parameter", "noise.seed"));
  CHECK(has("prop", "slider-1.mass"));
  CHECK(has("setting", "settings.dt"));
  const auto events = r.events();
  REQUIRE_FALSE(events.empty());
  CHECK(events.back().kind == "stop");
  CHECK(events.back().value == "done");
  CHECK_FALSE(r.log().empty());  // the slider's last values, said at the end

  std::map<std::string, std::string> copied;  // path -> its copy
  for (const auto& s : m.at("source").items()) copied[s.string_or("path")] = s.string_or("copied");
  const auto primary = r.primary_source();
  REQUIRE(primary != nullptr);
  CHECK(primary->string_or("role") == "flow");
  CHECK(r.container.read(primary->string_or("copied")) == "{\"paperboat\": 1}\n");
  CHECK(copied.contains("paperboat_results_station"));                 // the station, by its folder
  CHECK(copied["paperboat_results_station/descriptor.toml"] == "sources/paperboat_results_station/descriptor.toml");
  CHECK(copied.contains("paperboat_results_station/domain/rig.cpp"));
  CHECK_FALSE(copied.contains("paperboat_results_station/build/rig.o"));  // a build folder
  CHECK_FALSE(copied.contains("paperboat_results_station/picture.bin"));  // not text
  CHECK(r.container.has("extensions/simplicial/run.json"));

  fs::remove_all(spool);
  fs::remove_all(station_dir);
  fs::remove_all(flow.parent_path());
}

TEST_CASE("parameters.csv records the value a variable or a formula gave, not the reference") {
  const fs::path spool = fresh_dir("paperboat_results_references");
  json graph = json::parse(rig::catalog().graph);
  for (auto& n : graph["nodes"])
    if (n["id"] == "pid-x") n["params"] = {{"kp", {{"var", "gain"}}}, {"kd", {{"expr", "2 * gain"}}}};
  const Ran ran = run_into(spool, graph);  // the variables: gain 2.5
  REQUIRE(ran.status == "done");
  const auto params = pbr::Results::open(ran.folder).parameters();
  const auto row = [&](const std::string& path) -> const pbr::Parameter* {
    for (const auto& p : params)
      if (p.kind == "parameter" && p.path == path) return &p;
    return nullptr;
  };
  // read back, a value is its text and its type: the number the variable and the formula gave, not {"var":"gain"}
  const auto* kp = row("pid-x.kp");
  const auto* kd = row("pid-x.kd");
  REQUIRE(kp != nullptr);
  REQUIRE(kd != nullptr);
  CHECK(kp->type == "f64");
  CHECK(std::get<std::string>(kp->value) == "2.5");
  CHECK(kd->type == "f64");
  CHECK(std::get<std::string>(kd->value) == "5");
  fs::remove_all(spool);
}

TEST_CASE("parameters.csv gives a formula variable the value the run computed for it") {
  const fs::path spool = fresh_dir("paperboat_results_formula_variable");
  const json variables = json::array({{{"name", "gain"}, {"type", "number"}, {"value", 2.5}},
                                      {{"name", "k"}, {"type", "number"}, {"expr", "2 * gain"}}});
  const Ran ran = run_into(spool, json::parse(rig::catalog().graph), {}, {}, {}, variables);
  REQUIRE(ran.status == "done");
  const auto params = pbr::Results::open(ran.folder).parameters();
  const pbr::Parameter* gain = nullptr;
  const pbr::Parameter* k = nullptr;
  for (const auto& p : params) {
    if (p.kind == "variable" && p.name == "gain") gain = &p;
    if (p.kind == "variable" && p.name == "k") k = &p;
  }
  REQUIRE(gain != nullptr);
  REQUIRE(k != nullptr);
  CHECK(std::get<std::string>(gain->value) == "2.5");
  CHECK(k->type == "f64");
  CHECK(std::get<std::string>(k->value) == "5");  // the formula's, not an empty cell
  CHECK(k->description == "= 2 * gain");
  fs::remove_all(spool);
}

TEST_CASE("a random flow run again with the seed its results keep gives the same tables (#465)") {
  const fs::path spool = fresh_dir("paperboat_results_seeds");
  const auto tables = [&](double seed) {
    const Ran ran = run_into(spool, random_flow(seed));
    const auto r = pbr::Results::open(ran.folder);
    return std::pair(part_hash(r, "tables/main.csv"), seed_of(r, "noise"));
  };
  // seeded: the same seed, the same tables
  const auto [seeded, seven] = tables(7);
  CHECK(seven == 7);
  CHECK(tables(7).first == seeded);
  // unseeded: it draws one and says it; that seed again gives its tables
  const auto [drawn, seed] = tables(0);
  REQUIRE(seed.has_value());
  CHECK(*seed != 0);
  CHECK(tables(static_cast<double>(*seed)).first == drawn);
  CHECK(drawn != seeded);
  fs::remove_all(spool);
}

TEST_CASE("the spool keeps the last runs, and --results gets the zip form (#465)") {
  const fs::path spool = fresh_dir("paperboat_results_kept");
  const fs::path target = fresh_dir("paperboat_results_target") / "runs" / "rig-run.pbr";
  write(spool / ".20000101-000000-000-1-run-1.pbr.writing" / "manifest.toml", "left by a crash");
  for (int i = 0; i < 4; ++i) run_into(spool, random_flow(1), {}, {}, i == 3 ? target : fs::path());
  std::vector<std::string> left;
  for (const auto& e : fs::directory_iterator(spool)) left.push_back(e.path().filename().string());
  CHECK(left.size() == core::kKeptRuns);
  for (const auto& name : left) CHECK(name.ends_with(".pbr"));  // the crash's folder went first

  REQUIRE(fs::is_regular_file(target));
  const auto zipped = pbr::Results::open(target);
  CHECK(zipped.container.form == "zip");
  for (const auto& [part, state] : zipped.check()) CHECK(state == "ok");
  CHECK(zipped.manifest().at("results").at("run").at("status").as_string() == "finished");
  CHECK_FALSE(fs::exists(target.parent_path() / ".rig-run.pbr.zipping"));
  fs::remove_all(spool);
  fs::remove_all(target.parent_path().parent_path());
}

TEST_CASE("a results file asked by --results keeps the mode of the one it replaces, and never a read-only one (#608)") {
  const fs::path dir = fresh_dir("paperboat_results_mode");
  const fs::path target = dir / "rig.pbr";
  write(target, "an earlier run");
  const auto run = [&] {
    core::RunResults results({.run = "run-1", .engine = "rig", .target = target, .spool = dir / "spool"});
    results.add({{"type", "run.finished"}, {"run", "run-1"}, {"status", "done"}});
    return results.error();
  };
  const fs::perms mine = fs::perms::owner_read | fs::perms::owner_write;
  fs::permissions(target, mine);
  CHECK(run() == "");
  CHECK((fs::status(target).permissions() == mine));
  CHECK(pbr::Results::open(target).container.form == "zip");

  write(target, "an earlier run");
  fs::permissions(target, fs::perms::owner_read);
  CHECK_THAT(run(), ContainsSubstring("rig.pbr is read-only"));
  CHECK((fs::status(target).permissions() == fs::perms::owner_read));
  std::ifstream in(target);
  CHECK(std::string(std::istreambuf_iterator<char>(in), {}) == "an earlier run");
  CHECK_FALSE(fs::exists(dir / ".rig.pbr.zipping"));
  fs::permissions(target, mine);
  fs::remove_all(dir);
}

TEST_CASE("a run that never finishes leaves a readable folder, stopped where it stopped (#465)") {
  const fs::path spool = fresh_dir("paperboat_results_crash");
  fs::path folder;
  {
    core::RunResults results({.run = "run-1", .engine = "rig", .spool = spool});
    const auto sink = results.records();
    results.add({{"type", "run.started"}, {"run", "run-1"}});
    results.add({{"type", "run.seeds"}, {"run", "run-1"}, {"seeds", {{{"node", "noise"}, {"seed", 42}}}}});
    for (int i = 0; i < 5; ++i) {  // every series 0, as a station's module in Paperboat's station host leaves it
      const std::vector<core::Sample> samples = {
          {.node = "scope", .port = "a", .t = i * 0.1, .v = i * 1.0, .series = 0},
          {.node = "scope", .port = "b", .t = i * 0.1, .v = std::vector<double>{1.0 * i, -1.0 * i}, .series = 0},
          {.node = "readout", .port = "", .t = i * 0.1, .v = std::string("at ") + std::to_string(i), .series = 0}};
      sink(samples);
    }
    results.add({{"type", "log"}, {"level", "warn"}, {"text", "about to stop"}});
    folder = results.folder();
    CHECK_FALSE(results.finished());
  }  // gone without run.finished: as a crash leaves it
  REQUIRE(fs::is_directory(folder));
  CHECK(folder.filename().string().ends_with(".pbr.writing"));
  const auto r = pbr::Results::open(folder);
  CHECK(r.container.state == "writing");
  CHECK(r.stopped());
  CHECK(r.manifest().at("results").at("run").at("status").as_string() == "running");
  const auto ids = [&] {
    std::vector<std::string> out;
    for (const auto& c : r.columns("main")) out.push_back(c.id);
    return out;
  }();
  CHECK(ids == std::vector<std::string>{"t", "readout", "scope.a", "scope.b[1]", "scope.b[2]"});
  const auto b = r.series("scope.b");
  REQUIRE(b.t.size() >= 4);  // its rows up to the last whole one
  CHECK(std::get<double>(b.value[3].at(1)) == -3.0);
  CHECK(r.signal("readout")->string_or("type") == "text");
  CHECK(seed_of(r, "noise") == 42);
  fs::remove_all(spool);
}

TEST_CASE("a headless --run writes the results file PAPERBOAT_RESULTS names (#465)") {
  const fs::path dir = fresh_dir("paperboat_results_headless");
  const fs::path target = dir / "out" / "rig.pbr";
#if defined(_WIN32)
  _putenv_s("PAPERBOAT_RESULTS", target.string().c_str());
#else
  setenv("PAPERBOAT_RESULTS", target.string().c_str(), 1);
#endif
  const core::Station station{
      .engine = "rig", .catalog = &rig::catalog(), .run = {.dt = 0.01, .duration = 0.5, .real_time = false}};
  std::ostringstream out;
  const auto status = core::run_starter(station, out, std::vector<std::pair<std::string, std::string>>{});
#if defined(_WIN32)
  _putenv_s("PAPERBOAT_RESULTS", "");
#else
  unsetenv("PAPERBOAT_RESULTS");
#endif
  CHECK(status == "done");
  REQUIRE(fs::is_regular_file(target));
  const auto r = pbr::Results::open(target);
  CHECK(r.manifest().at("results").at("run").at("status").as_string() == "finished");
  CHECK(r.series("graph-x").t.size() > 10);
  fs::remove_all(dir);
}

// The kept bench run (engine/bench/results/pid-position.pbr): what `paperboat run --results` wrote of a station's
// module in Paperboat's station host, kept for JulixBase.jl's cross-check. CI's station host check writes it again
// and holds the new one to it table by table; web/scripts/results-read.ts reads it with the kit's reader.
TEST_CASE("the kept bench run reads back whole with the engine's reader (#465)") {
  const fs::path kept = fs::path(PAPERBOAT_BENCH_RESULTS) / "pid-position.pbr";
  REQUIRE(fs::is_regular_file(kept));
  const auto r = pbr::Results::open(kept);
  CHECK(r.container.form == "zip");
  CHECK(r.container.state == "complete");
  CHECK(r.unknown().empty());
  for (const auto& [part, state] : r.check()) CHECK(state == "ok");
  const auto& results = r.manifest().at("results");
  CHECK(results.at("guaranteed").as_bool());
  CHECK(results.at("run").at("status").as_string() == "finished");
  bool module = false;
  for (const auto& c : r.manifest().at("component").items())
    if (c.string_or("kind") == "module") module = c.string_or("sha256").starts_with("sha256:");
  CHECK(module);
  REQUIRE_FALSE(r.tables.empty());
  for (const auto* t : r.tables) {
    const std::string id = t->string_or("id");
    const auto columns = r.columns(id);
    REQUIRE(columns.size() > 1);
    CHECK(columns.front().id == "t");
    CHECK(static_cast<std::int64_t>(columns.front().values.size()) == t->at("rows").as_int());
    for (const auto& c : columns) CHECK(c.values.size() == columns.front().values.size());
  }
  CHECK(r.events().back().kind == "stop");
  CHECK_FALSE(r.parameters().empty());
}
