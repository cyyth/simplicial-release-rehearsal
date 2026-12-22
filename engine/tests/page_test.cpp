// A session over a Page that isn't the station's own code (page.hpp, paperboat#301): what Paperboat's station host
// serves for a station's module. The session keeps the protocol; the page answers everything it computes.
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <condition_variable>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <paperboat/pbr/results.hpp>

#include "paperboat/core/page.hpp"
#include "paperboat/core/server.hpp"
#include "received.hpp"

using Catch::Matchers::ContainsSubstring;
namespace core = paperboat::core;
namespace pbr = paperboat::pbr;
using json = nlohmann::json;

namespace {

// A page that answers from canned JSON and says what it was asked.
struct Asked {
  std::mutex mutex;
  std::condition_variable changed;
  std::vector<std::string> calls;
  json last_run_settings, last_graph, last_analysis;
  bool last_run_paced = true;
  bool hold = false;
  std::vector<std::string> keys_seen;
  std::vector<core::RunDataSource> run_sources;
  std::string run_status = "done";
  void add(std::string call) {
    std::lock_guard lock(mutex);
    calls.push_back(std::move(call));
    changed.notify_all();
  }
};

class CannedPage final : public core::Page {
 public:
  // `dir`: a station host's page for the station there (it only relaunches on station.restart)
  explicit CannedPage(Asked& asked, std::filesystem::path dir = {}) : asked_(asked) {
    if (!dir.empty()) {
      info_.dir = std::move(dir);
      info_.rebuilds = false;
    }
    info_.engine = "canned";
    info_.domain = "canned";
    info_.run.real_time = false;
    info_.station = {{"objects", json::array({{{"id", "tank"}, {"type", "tank"}}})}};
    info_.variables = json::array({{{"name", "level"}, {"type", "number"}, {"value", 1}}});
  }
  const core::PageInfo& info() const override { return info_; }
  core::PageHello hello() override {
    asked_.add("hello");
    return {.station_view = {{"view", "scene"}},
            .flows = json::array({"signal"}),
            .catalog = {{"type", "catalog"}, {"blocks", json::array()}},
            .graph = {{"nodes", json::array()}, {"edges", json::array()}}};
  }
  std::vector<json> show(const json& station, const json& variables, bool report) override {
    asked_.add("show");
    if (variables.is_array() && !variables.empty() && variables[0].value("value", json()) == "bad")
      throw core::PageError(core::PageError::Kind::variables, "level: not a number", "level");
    std::vector<json> out;
    if (report) out.push_back({{"type", "variables.values"}, {"values", {{"level", variables[0]["value"]}}}});
    out.push_back({{"type", "scene"}, {"entities", json::array()}, {"objects", station["objects"].size()}});
    return out;
  }
  json values(const json& variables) override {
    asked_.add("values");
    return {{"level", variables[0]["value"]}};
  }
  json analyse(const json& request, const json&, const json&) override {
    asked_.last_analysis = request;
    asked_.add("analyse");
    return {{"type", "analysis.result"}, {"id", request["id"]}, {"result", "canned"}};
  }
  core::FlowStart flow_start(const json& psf) override {
    asked_.add("flow_start");
    return {.graph = {{"nodes", json::array()}},
            .station = info_.station,
            .variables = info_.variables,
            .run = psf.is_object() ? psf.value("run", json()) : json(),
            .misfits = {"objects.x: no object x"}};
  }
  std::string run(const std::string& id, const json& graph, const json&, const json&, const json& settings,
                  const core::Emit& emit, const core::Records&, const core::LiveRun& live,
                  const std::stop_token&) override {
    std::vector<core::RunDataSource> sources;
    std::string status;
    {
      std::lock_guard lock(asked_.mutex);
      asked_.last_graph = graph;
      asked_.last_run_settings = settings;
      asked_.last_run_paced = live.paced;
      sources = asked_.run_sources;
      status = asked_.run_status;
      if (live.keys)
        for (const auto& k : live.keys()) asked_.keys_seen.push_back(k);
    }
    asked_.add("run");
    emit({{"type", "run.started"}, {"run", id}});
    if (live.report_source)
      for (const auto& source : sources) live.report_source(source);
    {
      std::unique_lock lock(asked_.mutex);
      asked_.changed.wait_for(lock, std::chrono::seconds(10), [&] { return !asked_.hold; });
    }
    emit({{"type", "run.finished"}, {"run", id}, {"status", status}});
    return status;
  }

 private:
  Asked& asked_;
  core::PageInfo info_;
};

}  // namespace

TEST_CASE("interactive and headless Page runs persist host-reported data sources") {
  struct ScopedHome {
    std::filesystem::path path =
        std::filesystem::temp_directory_path() /
        ("pb-page-data-source-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    const char* previous = std::getenv("PAPERBOAT_HOME");
    std::string saved = previous ? previous : "";
    ScopedHome() {
      std::filesystem::remove_all(path);
      setenv("PAPERBOAT_HOME", path.c_str(), 1);
    }
    ~ScopedHome() {
      if (previous) setenv("PAPERBOAT_HOME", saved.c_str(), 1);
      else unsetenv("PAPERBOAT_HOME");
      std::filesystem::remove_all(path);
    }
  } scoped_home;
  const auto& home = scoped_home.path;

  const auto source = [&](const std::string& name, const std::string& bytes) {
    return core::RunDataSource{
        .file = home / name, .bytes = bytes.size(), .sha256 = "sha256:" + pbr::sha256_hex(bytes)};
  };
  const auto result_for = [&](const std::string& path) {
    const auto spool = home / "cache" / "simplicial" / "runs";
    if (!std::filesystem::is_directory(spool)) return std::filesystem::path();
    for (const auto& entry : std::filesystem::directory_iterator(spool)) {
      if (!entry.path().filename().string().ends_with(".pbr")) continue;
      const auto results = pbr::Results::open(entry.path());
      if (const auto* sources = results.manifest().find("source"))
        for (const auto& item : sources->items())
          if (item.string_or("path") == path && item.string_or("role") == "data") return entry.path();
    }
    return std::filesystem::path();
  };

  const auto hub = home / "hub";
  std::filesystem::create_directories(hub / ".paperboat");
  std::ofstream(hub / ".paperboat" / "hub.toml") << "";

  Asked interactive;
  interactive.run_sources = {source("hub/data/interactive.pbr", "interactive bytes")};
  std::vector<json> sent;
  std::mutex mutex;
  std::condition_variable got;
  {
    core::Session session(std::make_unique<CannedPage>(interactive), [&](const std::string& text) {
      std::lock_guard lock(mutex);
      receive(sent, text);
      got.notify_all();
    });
    session.on_message(json({{"type", "graph.run"},
                             {"graph", {{"nodes", json::array()}}},
                             {"flow_file", (hub / "flows" / "a.psf").string()}})
                           .dump());
    std::unique_lock lock(mutex);
    REQUIRE(got.wait_for(lock, std::chrono::seconds(10), [&] {
      return std::ranges::any_of(sent, [](const json& message) { return message.value("type", "") == "run.finished"; });
    }));
  }
  const auto interactive_result = result_for("data/interactive.pbr");  // from the saved flow's hub
  REQUIRE_FALSE(interactive_result.empty());
  const auto interactive_file = pbr::Results::open(interactive_result);
  CHECK(interactive_file.manifest().at("results").at("run").at("status").as_string() == "finished");

  Asked headless;
  headless.run_sources = {source("headless.pbr", "headless bytes")};
  CannedPage page(headless);
  std::ostringstream out;
  CHECK(core::run_starter(page, out) == "done");
  const auto headless_result = result_for("headless.pbr");
  REQUIRE_FALSE(headless_result.empty());
  const auto headless_file = pbr::Results::open(headless_result);
  CHECK(headless_file.manifest().at("results").at("run").at("status").as_string() == "finished");
  CHECK_FALSE(headless_file.manifest().at("source").items().empty());
}

TEST_CASE(
    "a session over another page: the handshake, a station's show, analyses and runs come from the page (paperboat#301)") {
  Asked asked;
  std::vector<json> sent;
  std::mutex mutex;
  std::condition_variable got;
  core::Session session(std::make_unique<CannedPage>(asked), [&](const std::string& text) {
    std::lock_guard lock(mutex);
    receive(sent, text);
    got.notify_all();
  });
  const auto of_type = [&](const std::string& type) {
    std::lock_guard lock(mutex);
    std::vector<json> out;
    for (const auto& m : sent)
      if (m.value("type", "") == type) out.push_back(m);
    return out;
  };
  // the handshake: hello with the page's engine and flows, its catalog, the starter's scene and the loads
  REQUIRE(of_type("hello").size() == 1);
  CHECK(of_type("hello")[0]["engine"] == "canned");
  CHECK(of_type("hello")[0]["flows"] == json::array({"signal"}));
  CHECK(of_type("catalog").size() == 1);
  CHECK(of_type("scene").size() == 1);
  CHECK(of_type("variables.values")[0]["values"]["level"] == 1);
  CHECK(of_type("graph.load").size() == 1);

  // variables.set: the page shows them; one it refuses comes back as the error the Variables card shows
  session.on_message(
      json({{"type", "variables.set"}, {"variables", {{{"name", "level"}, {"type", "number"}, {"value", "bad"}}}}})
          .dump());
  CHECK(of_type("variables.values").back()["error"] == "level: not a number");
  CHECK(of_type("variables.values").back()["at"] == "level");
  CHECK_THAT(of_type("log").back()["text"].get<std::string>(),
             ContainsSubstring("invalid variables: level: not a number"));
  CHECK(of_type("log").back()["msg"] == "simplicial.msg.invalid-variables");  // its entry in the catalogue

  const auto flow = std::filesystem::temp_directory_path() / "flows" / "nested" / "saved.psf";
  session.on_message(json({{"type", "analysis.request"},
                           {"id", "r0"},
                           {"analysis", "x"},
                           {"flow_file", flow.string()},
                           {"graph", {{"nodes", json::array()}}}})
                         .dump());
  CHECK(asked.last_analysis.at("graph").at("flow_dir") == flow.parent_path().generic_string());
  // analysis.request: the page's answer
  session.on_message(json({{"type", "analysis.request"}, {"id", "r1"}, {"analysis", "x"}}).dump());
  CHECK(of_type("analysis.result").back()["result"] == "canned");

  // graph.run: on the page, live (paced), with the keys held down
  session.on_message(json({{"type", "input"}, {"key", "KeyW"}, {"down", true}}).dump());
  session.on_message(json({{"type", "graph.run"},
                           {"graph", {{"nodes", json::array()}}},
                           {"flow_file", flow.string()},
                           {"settings", {{"duration", 2}}}})
                         .dump());
  {
    std::unique_lock lock(mutex);
    REQUIRE(got.wait_for(lock, std::chrono::seconds(10), [&] {
      for (const auto& m : sent)
        if (m.value("type", "") == "run.finished") return true;
      return false;
    }));
  }
  std::lock_guard lock(asked.mutex);
  CHECK(asked.last_graph.at("flow_dir") == flow.parent_path().generic_string());
  CHECK(asked.last_run_settings == json({{"duration", 2}}));
  CHECK(asked.last_run_paced);
  CHECK(asked.keys_seen == std::vector<std::string>{"KeyW"});
}

TEST_CASE(
    "a headless --run on another page: its flow file's start, never paced, --duration under the file's own (paperboat#301)") {
  Asked asked;
  CannedPage page(asked);
  std::ostringstream out;
  CHECK(core::run_starter(page, out, {{"level", "4"}}, 3.0) == "done");
  CHECK(asked.last_run_settings == json({{"duration", 3.0}}));
  CHECK_FALSE(asked.last_run_paced);
  CHECK_THAT(out.str(), ContainsSubstring("flow file: left out objects.x: no object x"));
  CHECK_THAT(out.str(), ContainsSubstring("\"run.finished\""));
  // --var for a variable the page doesn't have is refused, as a station refuses it
  CHECK_THROWS_WITH(core::run_starter(page, out, {{"nope", "1"}}), ContainsSubstring("no such variable"));
}

TEST_CASE(
    "a station host's main over its pages: the station's command line, PAPERBOAT_RUN, --psf and --catalog (paperboat#301)") {
  Asked asked;
  std::vector<core::PageStart> starts;
  const core::PageMaker pages = [&](const core::PageStart& start) {
    starts.push_back(start);
    return std::make_unique<CannedPage>(asked);
  };
  const auto dir = std::filesystem::temp_directory_path() /
                   ("pb-page-main-" + std::to_string(reinterpret_cast<std::uintptr_t>(&asked)));
  std::filesystem::create_directories(dir);
  const auto psf = dir / "lift.paperboat.psf";
  std::ofstream(psf) << R"({"paperboat": 1, "run": {"duration": 4}})";
  const auto call = [&](std::vector<std::string> args) {
    std::vector<char*> argv;
    for (auto& a : args) argv.push_back(a.data());
    std::ostringstream out;
    auto* was = std::cout.rdbuf(out.rdbuf());
    const int code = core::main(pages, static_cast<int>(argv.size()), argv.data(), 0);
    std::cout.rdbuf(was);
    return std::pair{code, out.str()};
  };

  ::setenv("PAPERBOAT_RUN", R"({"dt": 0.5})", 1);
  const auto [code, out] = call({"station", "--catalog", "--psf", psf.string()});
  ::unsetenv("PAPERBOAT_RUN");
  CHECK(code == 0);
  CHECK(json::parse(out) == json({{"blocks", json::array()}, {"objects", json::array()}}));
  REQUIRE(starts.size() == 1);
  CHECK(starts[0].run == json({{"dt", 0.5}}));
  CHECK(starts[0].psf == json({{"paperboat", 1}, {"run", {{"duration", 4}}}}));
  CHECK(starts[0].psf_name == "lift");

  // what the station's own main refuses, this one refuses the same way; a page that can't start says why
  CHECK(call({"station", "--nope"}).first == 2);
  ::setenv("PAPERBOAT_RUN", "{", 1);
  CHECK(call({"station", "--catalog"}).first == 2);
  ::setenv("PAPERBOAT_RUN", R"({"dt": "fast"})", 1);  // JSON, but not settings: refused before any page is made
  starts.clear();
  CHECK(call({"station", "--catalog"}).first == 2);
  CHECK(starts.empty());
  ::unsetenv("PAPERBOAT_RUN");
  CHECK(call({"station", "--psf", (dir / "missing.psf").string()}).first == 1);
  const core::PageMaker refusing = [](const core::PageStart&) -> std::unique_ptr<core::Page> {
    throw std::runtime_error("no module");
  };
  std::vector<std::string> args = {"station", "--catalog"};
  std::vector<char*> argv = {args[0].data(), args[1].data()};
  CHECK(core::main(refusing, 2, argv.data(), 0) == 1);
  std::filesystem::remove_all(dir);
}

TEST_CASE(
    "station.restart on a station host's page only relaunches: its station's CMakeLists.txt isn't built (paperboat#301)") {
  const auto dir = std::filesystem::temp_directory_path() /
                   ("pb-page-restart-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  std::filesystem::remove_all(dir);
  std::filesystem::create_directories(dir);
  std::ofstream(dir / "CMakeLists.txt") << "project(never_built)\n";
  std::mutex mutex;
  std::condition_variable restarted;
  bool relaunched = false;
  core::set_restart_handler([&] {
    std::lock_guard lock(mutex);
    relaunched = true;
    restarted.notify_all();
  });
  Asked asked;
  core::Session session(std::make_unique<CannedPage>(asked, dir), [](const std::string&) {});
  session.on_message(json({{"type", "station.restart"}}).dump());
  {
    std::unique_lock lock(mutex);
    REQUIRE(restarted.wait_for(lock, std::chrono::seconds(10), [&] { return relaunched; }));
  }
  core::set_restart_handler(nullptr);
  // nothing built: the folder holds only what it had
  std::vector<std::string> entries;
  for (const auto& e : std::filesystem::directory_iterator(dir)) entries.push_back(e.path().filename().string());
  CHECK(entries == std::vector<std::string>{"CMakeLists.txt"});
  std::filesystem::remove_all(dir);
}

TEST_CASE("shared station runs wait in order and a cancelled waiter never enters the page") {
  struct Shared {
    Shared() { setenv("PAPERBOAT_STATION_TOKEN", "test", 1); }
    ~Shared() { unsetenv("PAPERBOAT_STATION_TOKEN"); }
  } shared;
  Asked one, two, three;
  one.hold = true;
  std::mutex guard;
  std::condition_variable changed;
  std::vector<std::string> events;
  auto listen = [&](std::string prefix) {
    return [&, prefix](const std::string& text) {
      auto m = json::parse(text);
      const auto type = m.value("type", "");
      if (type.starts_with("run.")) {
        std::lock_guard lock(guard);
        events.push_back(prefix + type + m.value("status", ""));
        changed.notify_all();
      }
    };
  };
  core::Session a(std::make_unique<CannedPage>(one), listen("a"));
  core::Session b(std::make_unique<CannedPage>(two), listen("b"));
  core::Session c(std::make_unique<CannedPage>(three), listen("c"));
  auto await_event = [&](const std::string& event) {
    std::unique_lock lock(guard);
    return changed.wait_for(lock, std::chrono::seconds(5),
                            [&] { return std::find(events.begin(), events.end(), event) != events.end(); });
  };
  const auto run = json{{"type", "graph.run"}, {"graph", {{"nodes", json::array()}}}}.dump();
  a.on_message(run);
  REQUIRE(await_event("arun.started"));
  b.on_message(run);
  c.on_message(run);
  REQUIRE(await_event("brun.queued"));
  REQUIRE(await_event("crun.queued"));
  b.on_message(R"({"type":"run.cancel"})");
  REQUIRE(await_event("brun.finishedcancelled"));
  {
    std::lock_guard lock(one.mutex);
    one.hold = false;
    one.changed.notify_all();
  }
  REQUIRE(await_event("crun.finisheddone"));
  std::lock_guard lock(guard);
  CHECK(std::find(events.begin(), events.end(), "brun.started") == events.end());
  CHECK(std::find(events.begin(), events.end(), "arun.finisheddone") <
        std::find(events.begin(), events.end(), "crun.started"));
}
