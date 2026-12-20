// engine/core without a network: graphs, runs and sessions, with events collected.

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cmath>
#include <functional>
#include <filesystem>
#include <fstream>
#include <map>
#include <numbers>
#include <tuple>
#include <optional>
#include <stdexcept>
#include <mutex>
#include <sstream>
#include <stop_token>
#include <string>
#include <thread>
#include <vector>

#include <unistd.h>

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include "paperboat/core/server.hpp"
#include "paperboat/core/executor.hpp"
#include "paperboat/core/process.hpp"
#include "rig.hpp"
#include "received.hpp"
#include "stand_in_paperboat.hpp"

namespace core = paperboat::core;
namespace tk = paperboat::toolkit;
using core::json;
using Catch::Matchers::ContainsSubstring;
using Catch::Matchers::WithinAbs;

namespace {

// The test domain's starters ([graph] and [station] in data/rig.toml).
json starter_graph() { return json::parse(rig::catalog().graph); }
json starter_station() { return json::parse(rig::catalog().station); }

struct Collected {
  std::vector<json> messages;
  core::Emit emit() {
    return [this](const json& m) { messages.push_back(m); };
  }
  double last_signal(const std::string& node) const {
    double v = 0;
    for (const auto& m : messages)
      if (m["type"] == "signal" && m["node"] == node) v = m["v"];
    return v;
  }
};

class WrongVector final : public tk::Block {
 public:
  tk::Values step(const tk::Context&, const tk::Values&) override { return {{"state", tk::Vector{1, 2}}}; }
};

const tk::Registry& vector_registry() {
  static const tk::Registry registry = [] {
    tk::Registry r = tk::builtins();
    r.add(tk::define_block<WrongVector>(
        "vectors", {.type = "wrong-vector", .label = "Wrong vector", .outputs = {tk::vector_port("state", 3)}}));
    return r;
  }();
  return registry;
}

const tk::Catalog& vector_catalog() {
  static const tk::Catalog catalog = tk::load_descriptor(R"(
domain = "vectors"
[graph]
nodes = [{ id = "bad", type = "wrong-vector" }]
edges = []
)",
                                                         vector_registry());
  return catalog;
}

// A long block: it keeps working until the run's token says stop.
class Waiter final : public tk::Block {
 public:
  tk::Values step(const tk::Context& ctx, const tk::Values&) override {
    while (!ctx.stop_requested()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    return {{"y", 1.0}};
  }
};

const tk::Registry& stop_registry() {
  static const tk::Registry registry = [] {
    tk::Registry r = tk::builtins();
    r.add(tk::define_block<Waiter>("stop",
                                   {.type = "wait-for-stop", .label = "Wait for stop", .outputs = {{"y", "signal"}}}));
    return r;
  }();
  return registry;
}

const tk::Catalog& stop_catalog() {
  static const tk::Catalog catalog = tk::load_descriptor(R"(
domain = "stop"
[graph]
nodes = [{ id = "wait", type = "wait-for-stop" }]
edges = []
)",
                                                         stop_registry());
  return catalog;
}

}  // namespace

TEST_CASE("the starter run matches the reference result") {
  Collected out;
  const core::Station station{.engine = "test", .catalog = &rig::catalog(), .run = {.real_time = false}};
  const auto status =
      core::run("run-1", starter_graph(), starter_station(), station, out.emit(), nullptr, std::stop_token{});
  CHECK(status == "done");
  CHECK(out.messages.front()["type"] == "run.started");
  CHECK(out.messages.back()["type"] == "run.finished");
  // Frozen numbers. A PD loop on a 1 kg slider (poles -1.5 ± 1.32i): after 10 s it is
  // within e^-15 ≈ 3e-7 of rest.
  CHECK_THAT(out.last_signal("graph-x"), WithinAbs(3.597e-07, 1e-10));
  CHECK_THAT(out.last_signal("graph-v"), WithinAbs(-4.420e-07, 1e-10));
}

TEST_CASE("a block sees the run's stop token") {
  Collected out;
  const core::Station station{.engine = "test", .catalog = &stop_catalog(), .run = {.real_time = false}};
  std::stop_source stop;
  std::jthread cancel([&] {
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    stop.request_stop();
  });
  const auto status = core::run("stop", json::parse(stop_catalog().graph), nullptr, station, out.emit(), nullptr,
                                stop.get_token(), json{{"duration", 0}});
  CHECK(status == "cancelled");
}

TEST_CASE("a vector output must match its declared dimension") {
  const core::Station station{.engine = "test", .catalog = &vector_catalog(), .run = {.real_time = false}};
  const json catalog = json::parse(tk::catalog_message(vector_catalog()));
  const auto definition =
      std::ranges::find_if(catalog.at("blocks"), [](const json& block) { return block.at("type") == "wrong-vector"; });
  REQUIRE(definition != catalog.at("blocks").end());
  CHECK(definition->at("outputs").at(0).at("type") == "vector");
  CHECK(definition->at("outputs").at(0).at("dimension") == 3);

  Collected out;
  const auto graph = json::parse(vector_catalog().graph);
  CHECK(core::run("r", graph, nullptr, station, out.emit(), nullptr, {}) == "failed");
  CHECK(std::ranges::any_of(out.messages, [](const json& message) {
    return message.value("type", "") == "node.state" && message.value("node", "") == "bad" &&
           message.value("state", "") == "failed";
  }));
  CHECK(std::ranges::any_of(out.messages, [](const json& message) {
    return message.value("type", "") == "log" &&
           message.value("text", std::string{}).find("output bad.state has 2 values, expected 3") != std::string::npos;
  }));
}

TEST_CASE("a wire into a linked block is not a cycle; a missing station object fails") {
  auto station = core::make_station(starter_station(), rig::catalog());
  const auto g = core::prepare_graph(starter_graph(), rig::catalog(), station);
  CHECK(g.order.front() == "slider-1");  // read before anything uses it

  core::StationObjects empty;
  CHECK_THROWS_WITH(core::prepare_graph(starter_graph(), rig::catalog(), empty), ContainsSubstring("isn't there"));

  const json loop = {
      {"nodes", {{{"id", "a"}, {"type", "gain"}}, {{"id", "b"}, {"type", "gain"}}}},
      {"edges", {{{"from", {"a", "y"}}, {"to", {"b", "u"}}}, {{"from", {"b", "y"}}, {"to", {"a", "u"}}}}}};
  const auto looped = core::prepare_graph(loop, rig::catalog(), station);  // an algebraic loop, solved by the run
  REQUIRE(looped.loops.size() == 1);
  CHECK(looped.loops.at("a").blocks == std::vector<std::string>{"a", "b"});
  CHECK(looped.loops.at("a").torn == std::vector<core::PortRef>{{"b", "y"}});
}

TEST_CASE("a session started on a flow file sends the station's starter, and the file for the page to apply (#261)") {
  const auto& catalog = rig::catalog();
  const json starter = json::parse(catalog.station);
  json one = {
      {"paperboat", 1}, {"station", {{"name", "rig"}, {"version", "0.1.0"}}}, {"flow", json::parse(catalog.graph)}};
  one["overrides"]["objects"]["slider-1"]["props"]["mass"] = 4;
  one["variables"] = json::array({json{{"name", "gain"}, {"type", "number"}, {"value", 3}}});
  const json zero = {
      {"paperboat", 0}, {"station", "rig"}, {"flow", json::parse(catalog.graph)}, {"station_objects", starter}};
  for (const json& psf : {one, zero}) {
    core::Station station{.engine = "rig", .catalog = &catalog, .run = {.real_time = false}};
    station.initial_psf = psf;
    station.initial_psf_name = "flow";
    std::vector<json> sent;
    core::Session session(station, [&](const std::string& text) { receive(sent, text); });
    const auto of = [&](const char* type) {
      const auto it = std::ranges::find_if(sent, [&](const json& m) { return m["type"] == type; });
      REQUIRE(it != sent.end());
      return *it;
    };
    CHECK(of("station.load")["station"] == starter);  // never the file's header, nor its engine's name
    CHECK(std::ranges::none_of(sent, [](const json& m) { return m["type"] == "variables.load"; }));  // the rig has none
    CHECK(of("psf.load")["psf"] == psf);
    CHECK(of("psf.load")["name"] == "flow");
  }
}

TEST_CASE("a session sends the handshake, checks station edits and runs") {
  static const core::Station station{.engine = "test",
                                     .catalog = &rig::catalog(),
                                     .run = {.dt = 0.01, .duration = 0.5, .emit_every = 10, .real_time = false}};
  std::vector<json> sent;
  std::mutex mutex;
  {
    core::Session session(station, [&](const std::string& text) {
      std::lock_guard lock(mutex);
      receive(sent, text);
    });
    std::vector<std::string> types;
    for (const auto& m : sent) types.push_back(m["type"]);
    CHECK(types == std::vector<std::string>{"hello", "catalog", "scene", "station.load", "graph.load"});

    session.on_message(R"({"type": "station.set", "station": {"objects": [{"id": "x", "type": "nope"}]}})");
    CHECK(sent.back()["type"] == "log");
    CHECK(sent.back()["level"] == "error");

    // Variables (#36): each set is answered with what they come to, or why they don't hold.
    session.on_message(R"({"type": "variables.set", "variables": [{"name": "k", "type": "number", "value": 2},
                                                                     {"name": "k2", "type": "number", "expr": "k * k"}]})");
    auto last = [&](const char* type) {
      for (auto it = sent.rbegin(); it != sent.rend(); ++it)
        if ((*it)["type"] == type) return *it;
      return json();
    };
    CHECK(last("variables.values")["values"] == json{{"k", 2.0}, {"k2", 4.0}});
    session.on_message(
        R"({"type": "variables.set", "variables": [{"name": "k2", "type": "number", "expr": "kk * 2"}]})");
    CHECK(last("variables.values")["at"] == "k2");
    CHECK_THAT(last("variables.values")["error"].get<std::string>(), ContainsSubstring("unknown variable \"kk\""));
    session.on_message(R"({"type": "variables.set", "variables": []})");
    CHECK(last("variables.values")["values"] == json::object());

    session.on_message(R"({"type": "graph.run", "graph": )" + starter_graph().dump() + "}");
    // Wait for it: closing a session cancels its run.
    for (int i = 0; i < 500; ++i) {
      {
        std::lock_guard lock(mutex);
        if (sent.back()["type"] == "run.finished") break;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
  }
  CHECK(sent.back()["type"] == "run.finished");
  CHECK(sent.back()["status"] == "done");
}

TEST_CASE("hello says the Station is hidden when the descriptor says so") {
  const auto shown = tk::load_descriptor("domain = \"rig\"\n", rig::registry());
  const auto hidden = tk::load_descriptor("domain = \"rig\"\n[station]\nvisible = false\n", rig::registry());
  const auto axes = tk::load_descriptor("domain = \"rig\"\n[station]\norientation = \"axes\"\n", rig::registry());
  for (const auto* catalog : {&shown, &hidden, &axes}) {
    const core::Station station{.engine = "test", .catalog = catalog};
    std::vector<json> sent;
    {
      core::Session session(station, [&](const std::string& text) { receive(sent, text); });
    }
    REQUIRE(!sent.empty());
    CHECK(sent.front()["type"] == "hello");
    CHECK(sent.front()["station"].value("visible", true) == (catalog != &hidden));
    CHECK(sent.front()["station"].value("orientation", std::string{"cube"}) == (catalog == &axes ? "axes" : "cube"));
  }
}

TEST_CASE("the hello says who the server is: the same id on every connection of one process (#395)") {
  const auto catalog = tk::load_descriptor("domain = \"rig\"\n", rig::registry());
  const core::Station station{.engine = "test", .catalog = &catalog};
  std::vector<json> first, second;
  {
    core::Session session(station, [&](const std::string& text) { receive(first, text); });
  }
  {
    core::Session session(station, [&](const std::string& text) { receive(second, text); });
  }
  REQUIRE(!first.empty());
  REQUIRE(!second.empty());
  const json id = first.front()["server"];
  REQUIRE(id.is_string());
  CHECK(id.get<std::string>().size() == 32);
  CHECK(second.front()["server"] == id);
  CHECK(id == core::server_id());
  CHECK(std::getenv(core::kServerIdEnv) == nullptr);  // nothing this process starts inherits it
  CHECK(core::fresh_server_id().size() == 32);
  CHECK(core::fresh_server_id() != core::fresh_server_id());  // a supervisor's, new for each loop of starts
}

// paperboat 0.6.0, QA N2: a station host serving for Simplicial 0.3.0 gives the keys its schema accepts, and each message
// leaves out the rest: the hello's `server`, a toolkit's `plugin`, a log's `msg` (0.3.0 refuses all three)
TEST_CASE("a host that gives an older engine's schema keys gets messages with only those, toolkits and logs too") {
  // a checkout with one toolkit installed, its plugin a WebAssembly one
  namespace fs = std::filesystem;
  const fs::path root = fs::temp_directory_path() / ("paperboat_schema_keys_" + std::to_string(::getpid()));
  std::error_code ec;
  fs::remove_all(root, ec);
  const auto write = [](const fs::path& f, const std::string& text) {
    fs::create_directories(f.parent_path());
    std::ofstream(f) << text;
  };
  write(root / "commands.toml", "");
  write(root / "engine" / "toolkit" / "abc" / "toolkit.toml", "name = \"abc\"\n");
  write(root / "engine" / "toolkit" / "abc" / "lib" / "abc.plugin.wasm", "");
  struct Env {  // the environment as it was, and no schema keys, however the test ends
    std::vector<std::pair<std::string, std::optional<std::string>>> saved;
    void set(const char* name, const std::string& value) {
      const char* v = std::getenv(name);
      saved.emplace_back(name, v ? std::optional<std::string>(v) : std::nullopt);
      setenv(name, value.c_str(), 1);
    }
    ~Env() {
      core::set_schema_keys({});
      for (auto it = saved.rbegin(); it != saved.rend(); ++it)
        it->second ? setenv(it->first.c_str(), it->second->c_str(), 1) : unsetenv(it->first.c_str());
    }
  } env;
  env.set("PAPERBOAT_ROOT", root.string());
  env.set("PAPERBOAT_BIN", stand_in::paperboat(root, "[[toolkits]]\nname = \"abc\"\nkind = \"optional\"\nrepo = \"" +
                                                         (root / "no-repo").generic_string() + "\"\n")
                               .string());

  const auto catalog = tk::load_descriptor("domain = \"rig\"\n", rig::registry());
  const core::Station station{.engine = "test", .catalog = &catalog};
  const auto talk = [&] {  // the hello, and the log of a toolkit.install with no name
    std::vector<json> sent;
    {
      core::Session session(station, [&](const std::string& text) { receive(sent, text); });
      session.on_message(json({{"type", "toolkit.install"}}).dump());
    }
    REQUIRE(sent.size() >= 2);
    json log;
    for (const auto& m : sent)
      if (m.value("type", "") == "log") log = m;
    return std::pair{sent.front(), log};
  };
  const auto plugin_of = [](const json& hello) {
    for (const auto& t : hello.value("toolkits", json::array()))
      if (t.value("name", "") == "abc") return t.value("plugin", std::string("none"));
    return std::string("no abc");
  };
  {
    const auto [hello, log] = talk();  // no keys given: every key, as before
    CHECK(hello.contains("server"));
    CHECK(plugin_of(hello) == "wasm");
    CHECK(log.contains("msg"));
  }
  // Simplicial 0.3.0's schema
  core::set_schema_keys({
      {"hello", {"type", "protocol", "engine", "version", "station", "run", "toolkits", "native", "flows", "binary"}},
      {"ToolkitStatus",
       {"name", "repo", "description", "installed", "required", "version", "versions", "default", "builtin", "blocks",
        "packages", "busy"}},
      {"log", {"type", "level", "text", "node"}},
  });
  const auto [hello, log] = talk();
  core::set_schema_keys({});
  CHECK(hello["type"] == "hello");
  CHECK(hello["protocol"] == "paperboat/0");
  CHECK(hello.contains("run"));
  CHECK(!hello.contains("server"));
  CHECK(plugin_of(hello) == "none");  // the toolkit stays, without its plugin
  CHECK(log["type"] == "log");
  CHECK(log.contains("text"));
  CHECK(!log.contains("msg"));
  CHECK(talk().first.contains("server"));  // an empty map is none

  fs::remove_all(root, ec);
}

TEST_CASE("a descriptor with no starter graph, or an empty one, opens an empty canvas without an error") {
  // A station may ship no [graph] at all, or one with nodes = []: both open the same empty
  // canvas, and neither is an error (no station either, so no station.load).
  const std::vector<std::string> descriptors = {
      "domain = \"rig\"\n",
      "domain = \"rig\"\n[graph]\nnodes = []\n",
  };
  for (const auto& toml : descriptors) {
    INFO(toml);
    const auto catalog = tk::load_descriptor(toml, rig::registry());
    const core::Station station{.engine = "test", .catalog = &catalog};
    std::vector<json> sent;
    {
      core::Session session(station, [&](const std::string& text) { receive(sent, text); });
    }
    std::vector<std::string> types;
    for (const auto& m : sent) types.push_back(m["type"]);
    CHECK(types == std::vector<std::string>{"hello", "catalog", "scene", "graph.load"});
    const auto loaded = std::ranges::find_if(sent, [](const json& m) { return m.value("type", "") == "graph.load"; });
    REQUIRE(loaded != sent.end());
    CHECK((*loaded)["graph"] == json{{"nodes", json::array()}, {"edges", json::array()}});
    CHECK(std::ranges::none_of(sent, [](const json& m) { return m.value("type", "") == "log"; }));
  }
}

TEST_CASE("variables (#36): the same run with its numbers given by variables, and errors on the block") {
  const core::Station spec{.engine = "test", .catalog = &rig::catalog(), .run = {.real_time = false}};
  json graph = starter_graph();
  json station = starter_station();
  for (auto& n : graph["nodes"])
    if (n["id"] == "pid-x") n["params"] = {{"kp", {{"var", "kp"}}}, {"ki", 0}, {"kd", {{"expr", "0.75 * kp"}}}};
  station["objects"][0]["props"]["x0"] = {{"var", "start"}};
  const json variables = json::array({{{"name", "kp"}, {"type", "number"}, {"value", 4}},
                                      {{"name", "start"}, {"type", "number"}, {"value", 1}, {"unit", "m"}}});
  SECTION("resolved, the run is the reference run") {
    Collected out;
    CHECK(core::run("r", graph, station, spec, out.emit(), nullptr, {}, nullptr, variables) == "done");
    CHECK_THAT(out.last_signal("graph-x"), WithinAbs(3.597e-07, 1e-10));
  }
  SECTION("an unknown variable fails the run, on the block that names it") {
    graph["nodes"][1]["params"]["kp"] = {{"var", "kq"}};
    Collected out;
    CHECK(core::run("r", graph, station, spec, out.emit(), nullptr, {}, nullptr, variables) == "failed");
    bool marked = false;
    for (const auto& m : out.messages)
      if (m["type"] == "log" && m["level"] == "error") {
        CHECK(m["node"] == "pid-x");
        CHECK_THAT(m["text"].get<std::string>(), ContainsSubstring("unknown variable \"kq\" (kp?)"));
        marked = true;
      }
    CHECK(marked);
  }
  SECTION("a bad list fails the run, naming the variable") {
    Collected out;
    const json loop = json::array({{{"name", "kp"}, {"type", "number"}, {"expr", "kp + 1"}}, variables[1]});
    CHECK(core::run("r", graph, station, spec, out.emit(), nullptr, {}, nullptr, loop) == "failed");
    CHECK_THAT(out.messages.at(out.messages.size() - 2)["text"].get<std::string>(),
               ContainsSubstring("variables loop: kp → kp"));
  }
}

TEST_CASE("a headless run takes --var for a default variable") {
  static const auto catalog = tk::load_descriptor(R"(domain = "v"
import = ["base", "board"]
[[variables]]
name = "level"
value = 2
[[variables]]
name = "double"
expr = "2 * level"
[graph]
nodes = [{ id = "c", type = "constant", params = { value = { var = "double" } } }, { id = "show", type = "display" }]
edges = [{ from = ["c", "y"], to = ["show", "in"] }]
)");
  CHECK(core::with_vars(catalog, {{"level", "5"}})[0]["value"] == 5.0);
  CHECK(core::with_vars(catalog, {{"double", "7"}})[1]["value"] == 7.0);  // a formula set by hand
  CHECK(!core::with_vars(catalog, {{"double", "7"}})[1].contains("expr"));
  CHECK_THROWS_WITH(core::with_vars(catalog, {{"lvl", "5"}}),
                    ContainsSubstring("no such variable (this station has level, double)"));
  CHECK_THROWS_WITH(core::with_vars(catalog, {{"level", "high"}}), ContainsSubstring("a number, not \"high\""));
  const core::Station station{
      .engine = "test", .catalog = &catalog, .run = {.mode = core::RunSettings::Mode::Once, .real_time = false}};
  std::ostringstream out;
  CHECK(core::run_starter(station, out, {{"level", "5"}}) == "done");
  CHECK_THAT(out.str(), ContainsSubstring(R"("node":"show")"));
  CHECK_THAT(out.str(), ContainsSubstring(R"("v":10.0)"));
  const char* argv[] = {"station", "--run", "--var", "level=5"};
  const auto o = core::parse_options(4, const_cast<char**>(argv), 51301);
  CHECK(o.vars == std::vector<std::pair<std::string, std::string>>{{"level", "5"}});
}

TEST_CASE("a format 1 flow file's overrides make the headless starter, as the page applies them (#253)") {
  static const auto catalog = tk::load_descriptor(R"(domain = "v"
import = ["base", "board"]
[[variables]]
name = "level"
value = 2
[graph]
nodes = [{ id = "c", type = "constant", params = { value = { var = "level" } } }, { id = "show", type = "display" }]
edges = [{ from = ["c", "y"], to = ["show", "in"] }]
)");
  const json psf = {{"paperboat", 1},
                    {"station", {{"name", "v"}}},
                    {"overrides", {{"variables", {{"level", 5}, {"gone", 1}}}}},
                    {"variables", json::array({{{"name", "gain"}, {"type", "number"}, {"value", 3}}})},
                    {"flow", json::parse(catalog.graph)}};
  const auto start = core::flow_start(catalog, psf);
  REQUIRE(start.variables.size() == 2);
  CHECK(start.variables[0]["value"] == 5);
  CHECK(start.variables[1]["name"] == "gain");  // the flow's own
  CHECK(start.misfits == std::vector<std::string>{"variables.gone: the station has no variable gone"});
  core::Station station{
      .engine = "v", .catalog = &catalog, .run = {.mode = core::RunSettings::Mode::Once, .real_time = false}};
  station.initial_psf = psf;
  std::ostringstream out;
  CHECK(core::run_starter(station, out) == "done");
  CHECK_THAT(out.str(), ContainsSubstring(R"("v":5.0)"));
  CHECK_THAT(out.str(), ContainsSubstring("flow file: left out variables.gone"));
  std::ostringstream set;  // --var over the file's
  CHECK(core::run_starter(station, set, {{"level", "7"}}) == "done");
  CHECK_THAT(set.str(), ContainsSubstring(R"("v":7.0)"));
  CHECK_THROWS_WITH(core::flow_start(catalog, json{{"paperboat", 2}}), ContainsSubstring("newer"));
}

TEST_CASE("a format 1 flow file removes, changes and adds station objects, leaving out what doesn't fit (#253)") {
  const auto& catalog = rig::catalog();
  json psf = {{"paperboat", 1}, {"station", {{"name", "rig"}}}, {"flow", json::parse(catalog.graph)}};
  psf["overrides"]["objects"]["slider-1"]["props"] = {{"max_force", 9}, {"colour", 1}};
  psf["overrides"]["objects"]["slider-1"]["pos"] = json::array({4, 2});
  psf["overrides"]["objects"]["nobody"]["props"]["mass"] = 1;
  psf["overrides"]["added"] =
      json::array({json{{"id", "top-1"}, {"type", "spinner"}}, json{{"id", "x-1"}, {"type", "nothing"}}});
  const auto start = core::flow_start(catalog, psf);
  const json& objects = start.station.at("objects");
  REQUIRE(objects.size() == 2);
  CHECK(objects[0]["props"]["max_force"] == 9);
  CHECK(objects[0]["props"]["mass"] == 1);  // kept
  CHECK(objects[0]["pos"] == json({4, 2}));
  CHECK(objects[1]["id"] == "top-1");
  CHECK(start.misfits.size() == 3);  // colour, nobody, x-1
  json removing = psf;
  removing["overrides"] = {{"removed", json::array({"slider-1"})}};
  CHECK(core::flow_start(catalog, removing).station.at("objects").empty());
}

TEST_CASE("a format 1 flow file's station_objects are left out with a word, not silently (#304)") {
  const auto& catalog = rig::catalog();
  // format 0's copies in a file that says format 1 (hand-written): format 1 reads overrides only
  json psf = {{"paperboat", 1}, {"station", {{"name", "rig"}}}, {"flow", json::parse(catalog.graph)}};
  psf["station_objects"] = {
      {"objects", json::array({json{{"id", "slider-1"}, {"type", "slider"}, {"props", {{"mass", 9}}}}})}};
  const auto start = core::flow_start(catalog, psf);
  CHECK(start.station.at("objects").at(0).at("props").at("mass") == 1);  // the starter's
  REQUIRE(start.misfits.size() == 1);
  CHECK_THAT(start.misfits[0], ContainsSubstring("station_objects"));
  CHECK_THAT(start.misfits[0], ContainsSubstring("overrides"));
  // and a headless run says it: a warn line
  core::Station station{.engine = "rig", .catalog = &catalog, .run = {.duration = 0.1, .real_time = false}};
  station.initial_psf = psf;
  std::ostringstream out;
  core::run_starter(station, out);
  CHECK_THAT(out.str(), ContainsSubstring(R"("level":"warn")"));
  CHECK_THAT(out.str(), ContainsSubstring("flow file: left out station_objects"));
  // format 0 still takes them
  psf["paperboat"] = 0;
  CHECK(core::flow_start(catalog, psf).station.at("objects").at(0).at("props").at("mass") == 9);
}

TEST_CASE("a flow resolves file parameters beside the psf, leaving station properties beside the descriptor") {
  namespace fs = std::filesystem;
  const auto root = fs::canonical(fs::temp_directory_path()) / ("pb-flow-files-" + std::to_string(::getpid()));
  const auto descriptor = root / "station" / "descriptor.toml", psf = root / "flows" / "nested" / "test.psf";
  fs::create_directories(descriptor.parent_path());
  fs::create_directories(psf.parent_path());
  REQUIRE(fs::current_path() != psf.parent_path());
  tk::Config seen;
  std::string object_file;
  tk::Registry registry;
  auto probe =
      tk::define_block<rig::Pd>("rig", {.type = "probe",
                                        .label = "Probe",
                                        .outputs = {{"u"}},
                                        .params = {{.id = "relative", .type = "file", .default_text = "starter.csv"},
                                                   {.id = "absolute", .type = "file"},
                                                   {.id = "empty", .type = "file"},
                                                   {.id = "text", .type = "text"}}});
  probe.make = [&](const tk::Values& values, const tk::Config& config) {
    seen = config;
    return std::make_unique<rig::Pd>(values);
  };
  registry.add(std::move(probe));
  auto object = tk::define_object<rig::Spinner>(
      "rig",
      {.type = "fixture", .label = "Fixture", .role = "body", .props = {{.id = "file", .type = "file"}}, .links = {}});
  object.make = [&](const tk::Values& props) {
    object_file = std::get<std::string>(props.at("file"));
    return std::make_unique<rig::Spinner>(props);
  };
  registry.add(std::move(object));
  std::ofstream(descriptor) << R"(domain = "rig"
[station]
objects = [{ id = "part", type = "fixture", props = { file = "part.dat" } }]
[graph]
nodes = [{ id = "p", type = "probe" }]
edges = []
)";
  const auto catalog = tk::load_descriptor_file(descriptor, registry);
  const core::Station station{.engine = "rig", .catalog = &catalog, .run = {.duration = 0.01, .real_time = false}};
  const auto path = fs::relative(psf, fs::current_path()).string();
  const char* argv[] = {"station", "--run", "--psf", path.c_str()};
  // read_flow keeps the descriptor starter unless the file supplies a flow object.
  for (const char* saved :
       {R"({"paperboat":1})", R"({"paperboat":1,"flow":null})", R"({"paperboat":1,"flow":"not a graph"})"}) {
    CAPTURE(saved);
    std::ofstream(psf) << saved;
    seen.clear();
    REQUIRE(core::main(station, 4, const_cast<char**>(argv), 0) == 0);
    CHECK(seen.at("relative") == (descriptor.parent_path() / "starter.csv").string());
  }
  const auto absolute = (root / "fixed.csv").string();
  json saved = json::parse(R"({"paperboat":1,"variables":[{"name":"data","type":"file","value":"../measurements.csv"}],
    "flow":{"nodes":[{"id":"p","type":"probe","params":{"relative":{"var":"data"},"text":"../literal"}}],"edges":[]}})");
  saved["flow"]["nodes"][0]["params"]["absolute"] = absolute;
  std::ofstream(psf) << saved.dump();
  seen.clear();
  object_file.clear();
  REQUIRE(core::main(station, 4, const_cast<char**>(argv), 0) == 0);
  CHECK(seen.at("relative") == (root / "flows" / "measurements.csv").string());
  CHECK(seen.at("absolute") == absolute);
  CHECK(seen.at("empty").empty());
  CHECK(seen.at("text") == "../literal");
  CHECK(object_file == (descriptor.parent_path() / "part.dat").string());
  fs::remove_all(root);
}

TEST_CASE("a malformed flow file is refused with a message, never an abort (#253)") {
  const auto& catalog = rig::catalog();
  for (const char* text : {R"({"paperboat": "1"})", R"({"paperboat": 1, "overrides": []})",
                           R"({"paperboat": 1, "overrides": {"added": ["x"]}})",
                           R"({"paperboat": 1, "overrides": {"objects": {"slider-1": 5}}})",
                           R"({"paperboat": 1, "overrides": {"variables": []}})",
                           R"({"paperboat": 1, "overrides": {"removed": "slider-1"}})",
                           R"({"paperboat": 1, "overrides": {"objects": {"slider-1": {"props": []}}}})",
                           R"({"paperboat": 1, "variables": {}})", R"({"paperboat": 0, "variables": [1]})"}) {
    INFO(text);
    CHECK_THROWS_WITH(core::flow_start(catalog, json::parse(text)), ContainsSubstring("flow file: "));
  }
  // and the station says so: exit 2, a message on stderr
  const auto file = std::filesystem::temp_directory_path() / "paperboat_bad_flow.psf";
  std::ofstream(file) << R"({"paperboat": 1, "overrides": []})";
  const core::Station station{.engine = "rig", .catalog = &catalog, .run = {.real_time = false}};
  const std::string path = file.string();
  const char* argv[] = {"station", "--run", "--psf", path.c_str()};
  CHECK(core::main(station, 4, const_cast<char**>(argv), 51301) == 2);
  std::filesystem::remove(file);
}

TEST_CASE("a flow whose node id isn't a string fails with a message, never an abort (#297)") {
  static const auto catalog = tk::load_descriptor(R"(domain = "v"
import = ["base", "board"]
[graph]
nodes = [{ id = "c", type = "constant", params = { value = 1 } }, { id = "show", type = "display" }]
edges = [{ from = ["c", "y"], to = ["show", "in"] }]
)");
  // a flow file: refused as the other malformed shapes are, "flow file: …" (the station exits 2)
  for (const char* nodes : {R"([{"id": 7, "type": "constant", "params": {"value": 1}}])", R"([{"id": "c", "type": 3}])",
                            R"([5])", R"({"c": {}})"}) {
    INFO(nodes);
    json psf = {{"paperboat", 1}, {"station", {{"name", "v"}}}, {"flow", json::parse(catalog.graph)}};
    psf["flow"]["nodes"] = json::parse(nodes);
    CHECK_THROWS_WITH(core::flow_start(catalog, psf), ContainsSubstring("flow file: "));
  }
  json edges = {{"paperboat", 1}, {"flow", json::parse(catalog.graph)}};
  edges["flow"]["edges"] = 3;
  CHECK_THROWS_WITH(core::flow_start(catalog, edges), ContainsSubstring("flow file: "));
  // a graph from the page (graph.run): the run fails, with a message; nothing escapes the run's thread
  json graph = json::parse(catalog.graph);
  graph["nodes"][0]["id"] = 7;
  const core::Station station{
      .engine = "v", .catalog = &catalog, .run = {.mode = core::RunSettings::Mode::Once, .real_time = false}};
  Collected out;
  std::string status;
  CHECK_NOTHROW(status = core::run("r", graph, nullptr, station, out.emit(), nullptr, {}));
  CHECK(status == "failed");
  CHECK(std::ranges::any_of(
      out.messages, [](const json& m) { return m.value("type", "") == "log" && m.value("level", "") == "error"; }));
}

TEST_CASE(
    "a flow file reads as the page reads it: a null pos is no place, a format 0 list keeps the station's variables it leaves out (#253)") {
  static const auto catalog = tk::load_descriptor(R"(domain = "v"
import = ["base", "board"]
[[variables]]
name = "level"
value = 2
[[variables]]
name = "gain"
value = 1
[graph]
nodes = [{ id = "c", type = "constant", params = { value = { var = "level" } } }, { id = "show", type = "display" }]
edges = [{ from = ["c", "y"], to = ["show", "in"] }]
)");
  json zero = {{"paperboat", 0}, {"station", "v"}};
  zero["variables"] = json::array({json{{"name", "level"}, {"type", "number"}, {"value", 5}},
                                   json{{"name", "own"}, {"type", "number"}, {"value", 7}}});
  const auto vars = core::flow_start(catalog, zero).variables;
  REQUIRE(vars.size() == 3);  // the station's, in its order, then the file's own (upgrade() in project.ts)
  CHECK(vars[0]["value"] == 5);
  CHECK(vars[1]["name"] == "gain");
  CHECK(vars[2]["name"] == "own");
  json one = {{"paperboat", 1}, {"station", {{"name", "rig"}}}};
  one["overrides"]["objects"]["slider-1"]["pos"] = nullptr;
  CHECK_FALSE(core::flow_start(rig::catalog(), one).station.at("objects").at(0).contains("pos"));
}

TEST_CASE("a headless run prints only the protocol's JSON lines, whatever the station's code prints (#254)") {
  const auto began = std::chrono::steady_clock::now();
  const auto r =
      core::ProcessRunner::run_sync({PAPERBOAT_TEST_CHATTY_STATION, "--run"}, {}, {}, std::chrono::seconds(60));
  // the helper it leaves running (sleep 3) doesn't hold its stdout open: the protocol's copy isn't inherited
  CHECK(std::chrono::steady_clock::now() - began < std::chrono::milliseconds(2500));
  INFO("stdout:\n" << r.stdout_text << "\nstderr:\n" << r.stderr_text);
  CHECK(r.exit_code == 0);
  std::istringstream lines(r.stdout_text);
  std::string line;
  int parsed = 0;
  bool finished = false;
  while (std::getline(lines, line)) {
    INFO(line);
    REQUIRE(json::accept(line));
    finished = finished || json::parse(line).value("type", "") == "run.finished";
    ++parsed;
  }
  CHECK(parsed > 3);
  CHECK(finished);
  // what the station printed went to stderr
  CHECK_THAT(r.stderr_text, ContainsSubstring("LOG_SOLVER | info | CVODE"));
  CHECK_THAT(r.stderr_text, ContainsSubstring("a C++ library's line"));
  CHECK_THAT(r.stderr_text, ContainsSubstring("a raw write to descriptor 1"));
  // and what it printed before paperboat::main: in its main() and in a static constructor (#302)
  CHECK_THAT(r.stderr_text, ContainsSubstring("NOISY before paperboat::main"));
  CHECK_THAT(r.stderr_text, ContainsSubstring("and its C++ line"));
  CHECK_THAT(r.stderr_text, ContainsSubstring("a static constructor's line"));
}

// --- Not a simulation: a Step flow, a run that evaluates once, and a domain's own blocks
// sharing its state. None of them needs a station or physics.

namespace {

const tk::Catalog& catalog_of(const char* toml) {
  static std::map<std::string, tk::Catalog> cache;
  auto [it, fresh] = cache.try_emplace(toml);
  if (fresh) it->second = tk::load_descriptor(toml);
  return it->second;
}

std::vector<std::string> logs(const Collected& out) {
  std::vector<std::string> text;
  for (const auto& m : out.messages)
    if (m["type"] == "log") text.push_back(m["text"]);
  return text;
}

}  // namespace

TEST_CASE("a Step flow runs in the core: paths, a When on a key, Stop") {
  const auto& catalog = catalog_of(R"(
domain = "steps"
import = ["step", "base", "signal", "board"]
[graph]
nodes = [
  { id = "start", type = "start" }, { id = "wait", type = "wait", params = { seconds = 0.2 } },
  { id = "key", type = "key" }, { id = "when", type = "when" }, { id = "stop", type = "stop" },
  { id = "graph", type = "graph" }, { id = "clock", type = "clock" },
]
edges = [
  { from = ["start", "next"], to = ["wait", "in"] },
  { from = ["key", "pressed"], to = ["when", "cond"] },
  { from = ["when", "next"], to = ["stop", "in"] },
  { from = ["clock", "t"], to = ["graph", "in"] },
]
)");
  const core::Station station{
      .engine = "test", .catalog = &catalog, .run = {.dt = 0.01, .duration = 5, .real_time = false}};
  const json graph = json::parse(catalog.graph);

  SECTION("without the key, the path ends and the When listens until the limit") {
    Collected out;
    CHECK(core::run("r", graph, nullptr, station, out.emit(), nullptr, {}) == "done");
    std::vector<std::string> states;
    for (const auto& m : out.messages)
      if (m["type"] == "node.state")
        states.push_back(m["node"].get<std::string>() + ":" + m["state"].get<std::string>());
    CHECK(states == std::vector<std::string>{"wait:running", "wait:done"});
    CHECK(logs(out).back() == "stopped after 5 s");
  }
  SECTION("pressing the key starts the When's path, which reaches Stop") {
    Collected out;
    int calls = 0;
    core::KeysNow keys = [&] { return ++calls > 30 ? tk::KeySet{"Space"} : tk::KeySet{}; };
    CHECK(core::run("r", graph, nullptr, station, out.emit(), keys, {}) == "done");
    CHECK(logs(out).back() == "stopped by stop at t = 0.30 s");
  }
}

TEST_CASE("real-time pacing warns when computation falls behind the wall clock") {
  const auto& catalog = catalog_of(R"(
domain = "lag"
import = ["step", "base", "signal"]
[graph]
nodes = [{ id = "start", type = "start" }, { id = "key", type = "key" }, { id = "when", type = "when" }]
edges = [{ from = ["key", "pressed"], to = ["when", "cond"] }]
)");
  const core::Station station{
      .engine = "test", .catalog = &catalog, .run = {.dt = 0.01, .duration = 1, .real_time = true, .speed = 1000}};
  const json graph = json::parse(catalog.graph);
  Collected out;
  core::KeysNow slow = [] {
    std::this_thread::sleep_for(std::chrono::milliseconds(4));
    return tk::KeySet{};
  };  // ~0.4 s of work for 1 ms of wall budget
  core::run("r", graph, nullptr, station, out.emit(), slow, {});
  bool warned = false;
  for (const auto& m : out.messages)
    if (m["type"] == "log" && m["level"] == "warn" &&
        m["text"].get<std::string>().find("computation delay") != std::string::npos)
      warned = true;
  CHECK(warned);
}

TEST_CASE("a Step flow joins paths, says what it sees, loops while and restarts on a key") {
  const auto& catalog = catalog_of(R"(
domain = "steps2"
import = ["step", "base", "signal"]
)");
  const core::Station station{
      .engine = "test", .catalog = &catalog, .run = {.dt = 0.01, .duration = 5, .real_time = false}};
  auto run = [&](const json& graph, core::KeysNow keys = nullptr) {
    Collected out;
    CHECK(core::run("r", graph, nullptr, station, out.emit(), keys, {}) == "done");
    return out;
  };
  auto node = [](const char* id, const char* type, json params = json::object()) {
    return json{{"id", id}, {"type", type}, {"params", std::move(params)}};
  };
  auto wire = [](const char* a, const char* ap, const char* b, const char* bp) {
    return json{{"from", {a, ap}}, {"to", {b, bp}}};
  };

  SECTION("Join waits for both paths, then one goes on") {
    const json graph{
        {"nodes",
         {node("start", "start"), node("one", "constant"), node("when", "when"), node("a", "wait", {{"seconds", 0.1}}),
          node("b", "wait", {{"seconds", 0.3}}), node("join", "join"), node("say", "say", {{"text", "both here"}}),
          node("stop", "stop")}},
        {"edges",
         {wire("one", "y", "when", "cond"), wire("start", "next", "a", "in"), wire("when", "next", "b", "in"),
          wire("a", "next", "join", "in"), wire("b", "next", "join", "in"), wire("join", "next", "say", "in"),
          wire("say", "next", "stop", "in")}}};
    const auto out = run(graph);
    const auto text = logs(out);
    CHECK(std::ranges::count(text, "both here") == 1);
    CHECK(text.back() == "stopped by stop at t = 0.30 s");
  }
  SECTION("Repeat's count reaches a Say in the same lap; While ends the loop") {
    const json graph{{"nodes",
                      {node("start", "start"), node("repeat", "repeat", {{"times", 3.0}}),
                       node("say", "say", {{"text", "lap"}}), node("wait", "wait", {{"seconds", 0.05}}),
                       node("one", "constant"), node("again", "while"), node("stop", "stop")}},
                     {"edges",
                      {wire("start", "next", "repeat", "in"), wire("repeat", "loop", "say", "in"),
                       wire("repeat", "count", "say", "value"), wire("say", "next", "wait", "in"),
                       wire("wait", "next", "repeat", "in"), wire("repeat", "done", "again", "in"),
                       wire("one", "y", "again", "cond"), wire("again", "loop", "stop", "in")}}};
    const auto text = logs(run(graph));
    std::vector<std::string> laps;
    std::ranges::copy_if(text, std::back_inserter(laps), [](const std::string& t) { return t.starts_with("lap"); });
    CHECK(laps == std::vector<std::string>{"lap 1", "lap 2", "lap 3"});
    CHECK(text.back() == "stopped by stop at t = 0.15 s");
  }
  SECTION("a When set to restart starts its running path over") {
    const json graph{{"nodes",
                      {node("key", "key"), node("when", "when", {{"running", "restart"}}),
                       node("wait", "wait", {{"seconds", 0.5}}), node("stop", "stop")}},
                     {"edges",
                      {wire("key", "pressed", "when", "cond"), wire("when", "next", "wait", "in"),
                       wire("wait", "next", "stop", "in")}}};
    int calls = 0;
    // Pressed at the first step, released, pressed again at 0.2 s: the wait starts over.
    core::KeysNow keys = [&] {
      ++calls;
      return calls <= 2 || (calls > 20 && calls <= 22) ? tk::KeySet{"Space"} : tk::KeySet{};
    };
    CHECK(logs(run(graph, keys)).back() == "stopped by stop at t = 0.70 s");
  }
}

namespace words {

// The domain's shared state: a list of words, nothing physical.
struct Words final : tk::DomainState {
  std::vector<std::string> words{"fold", "launch", "watch"};
  double total = 0;
  std::optional<std::string> summary() const override { return "total " + std::to_string(static_cast<int>(total)); }
};
struct Lengths final : tk::Block {
  tk::Values step(const tk::Context& ctx, const tk::Values&) override {
    tk::List out;
    const auto& words = static_cast<Words*>(ctx.state)->words;
    for (const auto& w : words) {
      out.push_back(static_cast<double>(w.size()));
      ctx.progress(static_cast<double>(out.size()) / static_cast<double>(words.size()));
    }
    ctx.log("measured " + std::to_string(out.size()) + " words");
    return {{"y", out}};
  }
};
struct Total final : tk::Block {
  tk::Values step(const tk::Context& ctx, const tk::Values& in) override {
    double sum = 0;
    if (const auto* list = tk::get_if<tk::List>(in, "u"))
      for (double v : *list) sum += v;
    static_cast<Words*>(ctx.state)->total = sum;
    return {{"y", sum}};
  }
};
struct Count final : tk::Block {  // counts its own passes
  tk::Values step(const tk::Context&, const tk::Values&) override { return {{"y", ++n}}; }
  double n = 0;
};
struct Boom final : tk::Block {
  tk::Values step(const tk::Context&, const tk::Values&) override { throw std::runtime_error("boom"); }
};
// A step that takes a second and reports how far it is; it moves `at` toward its `curve`.
struct Slide final : tk::Step {
  void enter(const tk::Context&, const tk::Values&) override { done = 0; }
  std::string tick(const tk::Context& ctx, const tk::Values& in) override {
    done += ctx.dt;
    seen = tk::get_or(in, "curve", -1);
    return done >= 1 - ctx.dt / 2 ? "next" : "";
  }
  tk::Values outputs() const override { return {{"progress", done}}; }
  double done = 0, seen = -1;
};
struct Shown final : tk::Block {  // a monitor that shows its input as is
  tk::Values step(const tk::Context&, const tk::Values&) override { return {}; }
};

const tk::Registry& registry() {
  static const tk::Registry r = [] {
    tk::Registry out = tk::builtins();
    out.add(tk::define_block<Lengths>("words", {.type = "lengths", .label = "Lengths", .outputs = {{"y", "numbers"}}}));
    out.add(tk::define_block<Total>(
        "words", {.type = "total", .label = "Total", .inputs = {{"u", "numbers"}}, .outputs = {{"y"}}}));
    out.add(tk::define_block<Count>("words", {.type = "count", .label = "Count", .outputs = {{"y"}}}));
    out.add(tk::define_block<Boom>("words", {.type = "boom", .label = "Boom", .outputs = {{"y"}}}));
    out.add(tk::define_block<Slide>("words", {.type = "slide",
                                              .label = "Slide",
                                              .inputs = {{"in", "step"}, {"curve"}},
                                              .outputs = {{"next", "step"}, {"progress"}}}));
    out.add(tk::define_block<Shown>("words", {.type = "graph",
                                              .label = "Graph",
                                              .kind = tk::Kind::Monitor,
                                              .inputs = {{"in", "numbers"}},
                                              .instrument = "graph"}));
    return out;
  }();
  return r;
}

}  // namespace words

TEST_CASE("a run that evaluates once, with lists on the wires and a domain's own blocks") {
  static const tk::Catalog catalog = tk::load_descriptor(R"(
domain = "words"
[graph]
nodes = [{ id = "l", type = "lengths" }, { id = "t", type = "total" }, { id = "g", type = "graph" }]
edges = [{ from = ["l", "y"], to = ["t", "u"] }, { from = ["l", "y"], to = ["g", "in"] }]
)",
                                                         words::registry());

  const core::Station station{
      .engine = "test",
      .catalog = &catalog,
      .state = [] { return std::make_unique<words::Words>(); },
      .view = nullptr,
      .run = {.mode = core::RunSettings::Mode::Once, .real_time = false},
  };
  Collected out;
  CHECK(core::run("r", json::parse(catalog.graph), nullptr, station, out.emit(), nullptr, {}) == "done");
  std::vector<double> plotted;
  for (const auto& m : out.messages)
    if (m["type"] == "signal") plotted.push_back(m["v"]);
  CHECK(plotted == std::vector<double>{4, 6, 5});  // the list, by index
  // Every block queued, then block by block, each running then done; a block's progress, throttled but always ending at 1.
  std::vector<std::string> states;
  std::vector<double> progress;
  for (const auto& m : out.messages) {
    if (m["type"] == "node.state") states.push_back(m["node"].get<std::string>() + ":" + m["state"].get<std::string>());
    if (m["type"] == "node.progress" && m["node"] == "l") progress.push_back(m["fraction"]);
  }
  CHECK(states == std::vector<std::string>{"l:queued", "t:queued", "g:queued", "l:running", "l:done", "t:running",
                                           "t:done", "g:running", "g:done"});
  REQUIRE(progress.size() >= 2);
  CHECK_THAT(progress.front(), WithinAbs(1.0 / 3, 1e-9));
  CHECK(progress.back() == 1.0);
  const auto text = logs(out);
  CHECK(std::ranges::find(text, "total 15") != text.end());
  // What a block logs reaches the Console tagged with its id.
  CHECK(std::ranges::any_of(out.messages, [](const json& m) {
    return m["type"] == "log" && m.value("node", "") == "l" && m["text"] == "measured 3 words";
  }));
}

TEST_CASE("a run names the block at fault: an unknown type, or one that throws") {
  static const tk::Catalog catalog = tk::load_descriptor("domain = \"words\"\n", words::registry());
  const core::Station station{.engine = "test",
                              .catalog = &catalog,
                              .state = [] { return std::make_unique<words::Words>(); },
                              .view = nullptr,
                              .run = {.mode = core::RunSettings::Mode::Once, .real_time = false}};
  auto failed_node = [](const Collected& out) {
    for (const auto& m : out.messages)
      if (m["type"] == "node.state" && m["state"] == "failed") return m["node"].get<std::string>();
    return std::string();
  };

  Collected lost;
  const json old = {{"nodes", {{{"id", "w-1"}, {"type", "wordcount"}}}}, {"edges", json::array()}};
  CHECK(core::run("r", old, nullptr, station, lost.emit(), nullptr, {}) == "failed");
  CHECK(failed_node(lost) == "w-1");
  CHECK_THAT(logs(lost).back(), ContainsSubstring("unknown type \"wordcount\""));

  static const tk::Catalog signals =
      tk::load_descriptor("domain = \"f\"\nimport = [\"signal\", \"base\", \"board\"]\n");
  const core::Station fb{
      .engine = "test", .catalog = &signals, .run = {.mode = core::RunSettings::Mode::Once, .real_time = false}};
  Collected bad_f;
  const json typo = {{"nodes", {{{"id", "f-1"}, {"type", "function"}, {"params", {{"f", "sinn(t)"}}}}}},
                     {"edges", json::array()}};
  CHECK(core::run("r", typo, nullptr, fb, bad_f.emit(), nullptr, {}) == "failed");
  CHECK(failed_node(bad_f) == "f-1");
  CHECK_THAT(logs(bad_f).back(), ContainsSubstring("unknown function \"sinn\""));

  Collected bad_reserved;
  const json reserved = {{"nodes", {{{"id", "f-1"}, {"type", "function"}, {"params", {{"f", "sin + 1"}}}}}},
                         {"edges", json::array()}};
  CHECK(core::run("r", reserved, nullptr, fb, bad_reserved.emit(), nullptr, {}) == "failed");
  CHECK(failed_node(bad_reserved) == "f-1");
  CHECK_THAT(logs(bad_reserved).back(), ContainsSubstring("unknown name \"sin\""));

  Collected wired_fn;
  const json wired_graph = {{"nodes",
                             {{{"id", "c1"}, {"type", "constant"}, {"params", {{"value", 3.0}}}},
                              {{"id", "c2"}, {"type", "constant"}, {"params", {{"value", 4.0}}}},
                              {{"id", "fn"}, {"type", "function"}, {"params", {{"f", "2 * x + y"}}}},
                              {{"id", "show"}, {"type", "display"}}}},
                            {"edges",
                             {{{"from", {"c1", "y"}}, {"to", {"fn", "x"}}},
                              {{"from", {"c2", "y"}}, {"to", {"fn", "y"}}},
                              {{"from", {"fn", "y"}}, {"to", {"show", "in"}}}}}};
  CHECK(core::run("r", wired_graph, nullptr, fb, wired_fn.emit(), nullptr, {}) == "done");
  CHECK(wired_fn.last_signal("show") == 10.0);

  Collected boom;
  const json graph = {{"nodes", {{{"id", "l"}, {"type", "lengths"}}, {{"id", "b-1"}, {"type", "boom"}}}},
                      {"edges", json::array()}};
  CHECK(core::run("r", graph, nullptr, station, boom.emit(), nullptr, {}) == "failed");
  CHECK(failed_node(boom) == "b-1");
  CHECK(logs(boom).back() == "b-1: boom");
}

TEST_CASE("story groups run as steps, in sequence, handing on their results") {
  const auto& catalog = catalog_of(R"(
domain = "stories"
import = ["step", "base", "signal", "math", "board"]
)");
  const core::Station station{
      .engine = "test", .catalog = &catalog, .run = {.dt = 0.01, .duration = 5, .emit_every = 1, .real_time = false}};
  // Start → [simulate: ramp → gain, for 1 s] → [report: gain's result + 10, once].
  const json graph = {
      {"nodes",
       {{{"id", "start"}, {"type", "start"}},
        {{"id", "ramp"}, {"type", "ramp"}, {"params", {{"start", 0}, {"slope", 1}}}},
        {{"id", "double"}, {"type", "gain"}, {"params", {{"k", 2}}}},
        {{"id", "during"}, {"type", "graph"}},
        {{"id", "ten"}, {"type", "constant"}, {"params", {{"value", 10}}}},
        {{"id", "add"}, {"type", "sum"}},
        {{"id", "result"}, {"type", "display"}}}},
      {"edges",
       {{{"from", {"start", "next"}}, {"to", {"simulate", "in"}}},
        {{"from", {"simulate", "next"}}, {"to", {"report", "in"}}},
        {{"from", {"ramp", "y"}}, {"to", {"double", "u"}}},
        {{"from", {"double", "y"}}, {"to", {"during", "in"}}},
        {{"from", {"double", "y"}}, {"to", {"add", "a"}}},
        {{"from", {"ten", "y"}}, {"to", {"add", "b"}}},
        {{"from", {"add", "y"}}, {"to", {"result", "in"}}}}},
      {"groups",
       {{{"id", "simulate"}, {"kind", "story"}, {"nodes", {"ramp", "double", "during"}}, {"params", {{"seconds", 1}}}},
        {{"id", "report"}, {"kind", "story"}, {"nodes", {"ten", "add", "result"}}},
        {{"id", "tidy"}, {"kind", "visual"}, {"nodes", {"start"}}}}}};

  Collected out;
  CHECK(core::run("r", graph, nullptr, station, out.emit(), nullptr, {}) == "done");
  CHECK_THAT(out.last_signal("during"), WithinAbs(1.98, 1e-9));  // the last pass, t = 0.99 s
  CHECK_THAT(out.last_signal("result"), WithinAbs(11.98, 1e-9));  // report read simulate's result
  double first_result = -1;
  for (const auto& m : out.messages)
    if (m["type"] == "signal" && m["node"] == "result" && first_result < 0) first_result = m["t"];
  CHECK(first_result >= 0.99);  // report's blocks didn't run before its turn
  std::vector<std::string> states;
  for (const auto& m : out.messages)
    if (m["type"] == "node.state") states.push_back(m["node"].get<std::string>() + ":" + m["state"].get<std::string>());
  CHECK(states == std::vector<std::string>{"simulate:running", "simulate:done", "report:running", "report:done"});

  core::StationObjects none;
  json bad = graph;
  bad["groups"][0]["nodes"].push_back("start");
  CHECK_THROWS_WITH(core::prepare_graph(bad, catalog, none), ContainsSubstring("can't be inside a story"));
  bad = graph;
  bad["groups"][1]["nodes"].push_back("nobody");
  CHECK_THROWS_WITH(core::prepare_graph(bad, catalog, none), ContainsSubstring("isn't a block of the graph"));
}

TEST_CASE("a step's signal output feeds signal blocks, and back into it, a clock step later") {
  static const tk::Catalog catalog =
      tk::load_descriptor("domain = \"words\"\nimport = [\"step\", \"math\", \"board\"]\n", words::registry());
  const core::Station station{
      .engine = "test", .catalog = &catalog, .run = {.dt = 0.1, .duration = 5, .emit_every = 1, .real_time = false}};
  const json graph = {{"nodes",
                       {{{"id", "start"}, {"type", "start"}},
                        {{"id", "s"}, {"type", "slide"}},
                        {{"id", "half"}, {"type", "gain"}, {"params", {{"k", 0.5}}}},
                        {{"id", "g"}, {"type", "display"}}}},
                      {"edges",
                       {{{"from", {"start", "next"}}, {"to", {"s", "in"}}},
                        {{"from", {"s", "progress"}}, {"to", {"half", "u"}}},
                        {{"from", {"half", "y"}}, {"to", {"s", "curve"}}},  // back into the step: not a cycle
                        {{"from", {"half", "y"}}, {"to", {"g", "in"}}}}}};
  Collected out;
  CHECK(core::run("r", graph, nullptr, station, out.emit(), nullptr, {}) == "done");
  // The last pass saw the progress after the clock step before the last: 0.9, halved.
  CHECK_THAT(out.last_signal("g"), WithinAbs(0.45, 1e-9));
}

TEST_CASE("Step → Signal: a path sets a signal that signal blocks read, and it holds") {
  static const tk::Catalog catalog =
      tk::load_descriptor("domain = \"words\"\nimport = [\"step\", \"board\"]\n", words::registry());
  const core::Station station{
      .engine = "test", .catalog = &catalog, .run = {.dt = 0.1, .duration = 1, .emit_every = 1, .real_time = false}};
  // Start → [on: 2] → Wait 0.3 s → [off: 0]; one display reads each.
  const json graph = {{"nodes",
                       {{{"id", "start"}, {"type", "start"}},
                        {{"id", "on"}, {"type", "step_signal"}, {"params", {{"value", 2}}}},
                        {{"id", "wait"}, {"type", "wait"}, {"params", {{"seconds", 0.3}}}},
                        {{"id", "off"}, {"type", "step_signal"}, {"params", {{"value", 0}}}},
                        {{"id", "shown_on"}, {"type", "display"}},
                        {{"id", "shown_off"}, {"type", "display"}}}},
                      {"edges",
                       {{{"from", {"start", "next"}}, {"to", {"on", "in"}}},
                        {{"from", {"on", "next"}}, {"to", {"wait", "in"}}},
                        {{"from", {"wait", "next"}}, {"to", {"off", "in"}}},
                        {{"from", {"on", "y"}}, {"to", {"shown_on", "in"}}},
                        {{"from", {"off", "y"}}, {"to", {"shown_off", "in"}}}}}};
  Collected out;
  CHECK(core::run("r", graph, nullptr, station, out.emit(), nullptr, {}) == "done");
  CHECK(out.last_signal("shown_on") == 2.0);  // set once, held after the path moved on
  CHECK(out.last_signal("shown_off") == 0.0);
}

TEST_CASE("a story with reset starts its blocks afresh each time a path arrives") {
  static const tk::Catalog catalog =
      tk::load_descriptor("domain = \"words\"\nimport = [\"step\", \"board\"]\n", words::registry());
  const core::Station station{
      .engine = "test", .catalog = &catalog, .run = {.dt = 0.1, .duration = 5, .emit_every = 1, .real_time = false}};
  // Start → Repeat ×2 → [count, 0.3 s] → back to Repeat: the story runs twice, 3 passes each.
  auto graph = [](bool reset) {
    return json{{"nodes",
                 {{{"id", "start"}, {"type", "start"}},
                  {{"id", "rep"}, {"type", "repeat"}, {"params", {{"times", 2}}}},
                  {{"id", "c"}, {"type", "count"}},
                  {{"id", "shown"}, {"type", "display"}}}},
                {"edges",
                 {{{"from", {"start", "next"}}, {"to", {"rep", "in"}}},
                  {{"from", {"rep", "loop"}}, {"to", {"story", "in"}}},
                  {{"from", {"story", "next"}}, {"to", {"rep", "in"}}},
                  {{"from", {"c", "y"}}, {"to", {"shown", "in"}}}}},
                {"groups",
                 {{{"id", "story"},
                   {"kind", "story"},
                   {"nodes", {"c", "shown"}},
                   {"params", {{"seconds", 0.3}, {"reset", reset}}}}}}};
  };
  Collected kept, fresh;
  CHECK(core::run("r", graph(false), nullptr, station, kept.emit(), nullptr, {}) == "done");
  CHECK(core::run("r", graph(true), nullptr, station, fresh.emit(), nullptr, {}) == "done");
  CHECK(kept.last_signal("shown") == 6.0);  // the same block, counting on
  CHECK(fresh.last_signal("shown") == 3.0);  // a fresh block the second time
}

TEST_CASE("a story ends when its until input says so, and drops what it releases") {
  const auto& catalog = catalog_of(R"(
domain = "until"
import = ["step", "base", "signal", "math", "board"]
)");
  const core::Station station{
      .engine = "test", .catalog = &catalog, .run = {.dt = 0.1, .duration = 5, .emit_every = 1, .real_time = false}};
  // Start → [drive: ramp → push, estimate; until ramp > 0.45] → [after: 2 s].
  // push (released) drives something; estimate (held) is a result.
  auto graph = [](json until_from, double seconds) {
    json g = {{"nodes",
               {{{"id", "start"}, {"type", "start"}},
                {{"id", "ramp"}, {"type", "ramp"}, {"params", {{"start", 0}, {"slope", 1}}}},
                {{"id", "push"}, {"type", "gain"}, {"params", {{"k", 1}}}},
                {{"id", "estimate"}, {"type", "gain"}, {"params", {{"k", 2}}}},
                {{"id", "over"}, {"type", "threshold"}, {"params", {{"level", 0.45}}}},
                {{"id", "wait"}, {"type", "constant"}},
                {{"id", "force"}, {"type", "display"}},
                {{"id", "result"}, {"type", "display"}}}},
              {"edges",
               {{{"from", {"start", "next"}}, {"to", {"drive", "in"}}},
                {{"from", {"drive", "next"}}, {"to", {"after", "in"}}},
                {{"from", {"ramp", "y"}}, {"to", {"push", "u"}}},
                {{"from", {"ramp", "y"}}, {"to", {"estimate", "u"}}},
                {{"from", {"ramp", "y"}}, {"to", {"over", "u"}}},
                {{"from", {"push", "y"}}, {"to", {"force", "in"}}},
                {{"from", {"estimate", "y"}}, {"to", {"result", "in"}}}}},
              {"groups",
               {{{"id", "drive"},
                 {"kind", "story"},
                 {"nodes", {"ramp", "push", "estimate", "over"}},
                 {"params", {{"seconds", seconds}}},
                 {"release", json::array({json::array({"push", "y"})})}},
                {{"id", "after"}, {"kind", "story"}, {"nodes", {"wait"}}, {"params", {{"seconds", 2}}}}}}};
    if (!until_from.is_null()) g["edges"].push_back({{"from", until_from}, {"to", {"drive", "until"}}});
    return g;
  };
  auto left_at = [](const Collected& out) {
    // When drive's path moved on: the time of the frame in which `after` started (its
    // node.state comes before that frame's signals).
    bool started = false;
    for (const auto& m : out.messages) {
      if (m["type"] == "node.state" && m["node"] == "after" && m["state"] == "running") started = true;
      if (started && m["type"] == "signal" && m["node"] == "force") return m["t"].get<double>();
    }
    return -1.0;
  };

  Collected out;
  CHECK(core::run("r", graph({"over", "y"}, 0), nullptr, station, out.emit(), nullptr, {}) == "done");
  // ramp passes 0.45 at t = 0.45: an event (#126), so drive leaves there, between clock steps, after a pass
  // there, and `after` starts then (its first frame on the clock, at 0.5).
  CHECK_THAT(left_at(out), WithinAbs(0.5, 1e-9));
  CHECK(out.last_signal("force") == 0.0);  // released: unwired once drive is over
  CHECK_THAT(out.last_signal("result"), WithinAbs(0.9, 1e-9));  // held: drive's estimate at the crossing, 2 · 0.45

  // `seconds` is then a time limit: a condition that never comes still ends the story.
  Collected limited;
  CHECK(core::run("r", graph({"wait", "y"}, 0.3), nullptr, station, limited.emit(), nullptr, {}) == "done");
  CHECK_THAT(left_at(limited), WithinAbs(0.3, 1e-9));  // exactly its 0.3 s after it started at 0 (#126)

  // A release that isn't the story's output is refused, naming the story.
  core::StationObjects none;
  json bad = graph(nullptr, 1);
  bad["groups"][0]["release"] = json::array({json::array({"wait", "y"})});
  CHECK_THROWS_WITH(core::prepare_graph(bad, catalog, none), ContainsSubstring("isn't one of its blocks"));
  bad["groups"][0]["release"] = json::array({json::array({"push", "nope"})});
  CHECK_THROWS_WITH(core::prepare_graph(bad, catalog, none), ContainsSubstring("which push doesn't have"));
}

TEST_CASE("a released output reads 0 each time its story is over, the story run in a loop (#258)") {
  // Wires keep where they read (#258). A release removes a port, so they must look again: else `force` reads the
  // freed value, and `push` writes into it the next time round.
  const auto& catalog = catalog_of(R"(
domain = "until"
import = ["step", "base", "signal", "math", "board"]
)");
  const core::Station station{
      .engine = "test", .catalog = &catalog, .run = {.dt = 0.1, .duration = 3, .emit_every = 1, .real_time = false}};
  // Start → Repeat ×3 → [drive: ramp → push, 0.3 s, releases push.y] → [after: 0.3 s] → back to Repeat.
  const json g = {{"nodes",
                   {{{"id", "start"}, {"type", "start"}},
                    {{"id", "rep"}, {"type", "repeat"}, {"params", {{"times", 3}}}},
                    {{"id", "ramp"}, {"type", "ramp"}, {"params", {{"start", 0}, {"slope", 1}}}},
                    {{"id", "push"}, {"type", "gain"}, {"params", {{"k", 1}}}},
                    {{"id", "wait"}, {"type", "constant"}},
                    {{"id", "force"}, {"type", "display"}}}},
                  {"edges",
                   {{{"from", {"start", "next"}}, {"to", {"rep", "in"}}},
                    {{"from", {"rep", "loop"}}, {"to", {"drive", "in"}}},
                    {{"from", {"drive", "next"}}, {"to", {"after", "in"}}},
                    {{"from", {"after", "next"}}, {"to", {"rep", "in"}}},
                    {{"from", {"ramp", "y"}}, {"to", {"push", "u"}}},
                    {{"from", {"push", "y"}}, {"to", {"force", "in"}}}}},
                  {"groups",
                   {{{"id", "drive"},
                     {"kind", "story"},
                     {"nodes", {"ramp", "push"}},
                     {"params", {{"seconds", 0.3}}},
                     {"release", json::array({json::array({"push", "y"})})}},
                    {{"id", "after"}, {"kind", "story"}, {"nodes", {"wait"}}, {"params", {{"seconds", 0.3}}}}}}};
  Collected out;
  REQUIRE(core::run("r", g, nullptr, station, out.emit(), nullptr, {}) == "done");
  // `after`'s first frame shows drive's last pass (drive leaves after a pass there); its later ones read 0.
  int runs = 0, driven = 0, released = 0;
  bool after = false, first = false;
  for (const auto& m : out.messages) {
    if (m["type"] == "node.state" && m["node"] == "after") {
      after = first = m["state"] == "running";
      runs += after ? 1 : 0;
    }
    if (m["type"] != "signal" || m["node"] != "force") continue;
    if (after && !first) {
      INFO("t = " << m["t"].dump());
      CHECK(m["v"] == 0.0);  // released: unwired while drive is over
      ++released;
    } else if (!after && m["v"] != 0.0) {
      ++driven;
    }
    first = false;
  }
  CHECK(runs == 3);
  CHECK(driven > 0);
  CHECK(released >= 6);  // two frames in each of the three rounds
}

TEST_CASE("a magic block takes the ports of its form in a run") {
  const auto& catalog = catalog_of(R"(
domain = "magic"
import = ["step", "base", "board"]
)");
  const core::Station station{
      .engine = "test", .catalog = &catalog, .run = {.dt = 0.1, .duration = 2, .emit_every = 1, .real_time = false}};
  // Step form: Start → Compare(1 > 0) → yes → Stop. Signal form: If chooses 7 or 9.
  const json graph = {{"nodes",
                       {{{"id", "start"}, {"type", "start"}},
                        {{"id", "check"}, {"type", "compare"}, {"params", {{"form", "step"}, {"op", ">"}}}},
                        {{"id", "one"}, {"type", "constant"}, {"params", {{"value", 1}}}},
                        {{"id", "stop"}, {"type", "stop"}},
                        {{"id", "seven"}, {"type", "constant"}, {"params", {{"value", 7}}}},
                        {{"id", "pick"}, {"type", "if"}},
                        {{"id", "shown"}, {"type", "display"}}}},
                      {"edges",
                       {{{"from", {"start", "next"}}, {"to", {"check", "in"}}},
                        {{"from", {"one", "y"}}, {"to", {"check", "a"}}},
                        {{"from", {"check", "yes"}}, {"to", {"stop", "in"}}},
                        {{"from", {"one", "y"}}, {"to", {"pick", "cond"}}},
                        {{"from", {"seven", "y"}}, {"to", {"pick", "a"}}},
                        {{"from", {"pick", "y"}}, {"to", {"shown", "in"}}}}}};
  Collected out;
  CHECK(core::run("r", graph, nullptr, station, out.emit(), nullptr, {}) == "done");
  CHECK_THAT(logs(out).back(), ContainsSubstring("stopped by stop"));
  CHECK(out.last_signal("shown") == 7.0);

  // A wire to a port its form doesn't have fails, naming the block.
  json wrong = graph;
  wrong["nodes"][1]["params"]["form"] = "signal";
  Collected bad;
  CHECK(core::run("r", wrong, nullptr, station, bad.emit(), nullptr, {}) == "failed");
  CHECK_THAT(logs(bad).back(), ContainsSubstring("check (compare) has no input \"in\""));
}

TEST_CASE("a station can bring its own executor, driving the same run") {
  // An executor that runs ten passes on a clock of its own, as an event-driven or
  // external-solver run style would, and reports nothing but its frames.
  class Ten final : public core::Executor {
   public:
    std::string execute(core::Run& run) override {
      for (int k = 0; k < 10; ++k) {
        if (run.cancelled()) return "cancelled";
        run.at_time(k * 0.5);
        run.frame(run.pass(), k / 9.0);
      }
      run.log("info", "ten passes");
      return "done";
    }
  };
  int asked = 0;
  core::Station station{.engine = "test", .catalog = &rig::catalog(), .run = {.real_time = false}};
  station.executor = [&asked](const core::Graph& g, const core::RunSettings&) -> std::unique_ptr<core::Executor> {
    ++asked;
    if (g.has_steps) return nullptr;  // not its kind of graph: the core's choice
    return std::make_unique<Ten>();
  };
  Collected out;
  CHECK(core::run("r", starter_graph(), starter_station(), station, out.emit(), nullptr, {}) == "done");
  CHECK(asked == 1);
  const auto samples = std::ranges::count_if(
      out.messages, [](const json& m) { return m["type"] == "signal" && m["node"] == "graph-v"; });
  CHECK(samples == 10);
  CHECK(
      std::ranges::any_of(out.messages, [](const json& m) { return m["type"] == "log" && m["text"] == "ten passes"; }));
}

TEST_CASE("graph.run's settings override the station's run settings") {
  const core::RunSettings base{.duration = 10, .real_time = false};
  const auto s = core::with_overrides(base, json{{"duration", 2.5}, {"dt", 0.05}, {"speed", 0}});
  CHECK(s.duration == 2.5);
  CHECK(s.dt == 0.05);
  CHECK(s.speed == 0);
  CHECK(s.mode == base.mode);  // the station's to say
  CHECK(core::with_overrides(base, nullptr).duration == 10);
  CHECK(core::with_overrides(base, json{{"duration", 0}}).duration == 0);
  CHECK_THROWS_WITH(core::with_overrides(base, json{{"duration", -1}}), ContainsSubstring("duration"));
  CHECK_THROWS_WITH(core::with_overrides(base, json{{"dt", 0}}), ContainsSubstring("dt"));
  CHECK_THROWS_WITH(core::with_overrides(base, json{{"duration", "long"}}), ContainsSubstring("duration"));
  CHECK_THROWS_WITH(core::with_overrides(base, json{{"duration", 1e6}, {"dt", 1e-3}}), ContainsSubstring("10 million"));
  CHECK(core::settings_json(base)["mode"] == "clock");
  // hello.run names the solvers this engine has (#217): the UI offers no others.
  const json hello = core::settings_json(base);
  CHECK(std::ranges::find(hello["solvers"], "rk4") != hello["solvers"].end());
  CHECK(std::ranges::find(hello["solvers"], "discrete") != hello["solvers"].end());

  // The solver and its options (#196): given ones over the station's, checked.
  const auto o =
      core::with_overrides(base, json{{"solver", "rk45"}, {"solver_options", {{"rtol", 1e-8}, {"max_step", 0.001}}}});
  CHECK(o.solver == "rk45");
  CHECK(o.solver_options.rtol == 1e-8);
  CHECK(o.solver_options.max_step == 0.001);
  CHECK(o.solver_options.atol == paperboat::toolkit::solve::Options{}.atol);
  CHECK(core::settings_json(o)["solver_options"]["max_step"] == 0.001);
  CHECK_THROWS_WITH(core::with_overrides(base, json{{"solver_options", {{"tol", 1}}}}),
                    ContainsSubstring("no solver option tol"));
  CHECK_THROWS_WITH(core::with_overrides(base, json{{"solver_options", {{"sub_steps", 1.5}}}}),
                    ContainsSubstring("whole number"));
  CHECK_THROWS_WITH(core::with_overrides(base, json{{"solver_options", {{"sub_steps", 0}}}}),
                    ContainsSubstring("sub_steps"));

  // A run takes them: a shorter clock run ends sooner, a bad one fails before it starts.
  const core::Station station{.engine = "test", .catalog = &rig::catalog(), .run = base};
  Collected out;
  CHECK(core::run("r", starter_graph(), starter_station(), station, out.emit(), nullptr, {}, json{{"duration", 0.5}}) ==
        "done");
  double last_t = 0;
  for (const auto& m : out.messages)
    if (m["type"] == "signal") last_t = m["t"];
  CHECK_THAT(last_t, WithinAbs(0.5, 1e-9));
  Collected bad;
  CHECK(core::run("r", starter_graph(), starter_station(), station, bad.emit(), nullptr, {}, json{{"dt", -1}}) ==
        "failed");
  CHECK(bad.messages.back()["status"] == "failed");
  // A run's "auto" solvers are its own (set on the thread that runs it, while it runs): the
  // thread's are as they were after it, so the next run, or a test, isn't on its solver.
  Collected euler;
  CHECK(core::run("r", starter_graph(), starter_station(), station, euler.emit(), nullptr, {},
                  json{{"solver", "euler"}, {"duration", 0.1}}) == "done");
  CHECK(paperboat::toolkit::solve::make()->name() == "rk4");

  // An infinite run (duration = 0) runs until cancelled
  std::stop_source stop;
  int steps_seen = 0;
  auto emit_fn = [&](const json& m) {
    if (m.value("type", "") == "signal") {
      if (++steps_seen >= 5) stop.request_stop();
    }
  };
  CHECK(core::run("inf", starter_graph(), starter_station(), station, emit_fn, nullptr, stop.get_token(),
                  json{{"duration", 0}}) == "cancelled");
  CHECK(steps_seen >= 5);
}

TEST_CASE(
    "a feedback loop through a block without feedthrough runs; an unsolvable algebraic loop fails, naming a block") {
  // x' = -k x as a loop: integrator → gain (k = -2) → back into the integrator. No station
  // object closes it: the integrator gives its state before it reads its input.
  const json loop = {{"nodes",
                      {{{"id", "int"}, {"type", "test_integrator"}, {"params", {{"initial", 1.0}}}},
                       {{"id", "k"}, {"type", "gain"}, {"params", {{"k", -2.0}}}},
                       {{"id", "plot"}, {"type", "graph"}}}},
                     {"edges",
                      {{{"from", {"int", "y"}}, {"to", {"k", "u"}}},
                       {{"from", {"k", "y"}}, {"to", {"int", "u"}}},
                       {{"from", {"int", "y"}}, {"to", {"plot", "in"}}}}}};
  const core::Station station{.engine = "test",
                              .catalog = &rig::catalog(),
                              .run = {.dt = 0.01, .duration = 1, .emit_every = 1, .real_time = false}};
  Collected out;
  REQUIRE(core::run("r", loop, nullptr, station, out.emit(), nullptr, {}) == "done");
  // Forward Euler of x' = -2x from 1: (1 - 0.02)^100 at t = 1; e^-2 ≈ 0.1353 in the limit.
  CHECK_THAT(out.last_signal("plot"), WithinAbs(std::pow(0.98, 100), 1e-12));

  const json algebraic = {
      {"nodes", {{{"id", "a"}, {"type", "gain"}}, {{"id", "b"}, {"type", "gain"}}}},
      {"edges", {{{"from", {"a", "y"}}, {"to", {"b", "u"}}}, {{"from", {"b", "y"}}, {"to", {"a", "u"}}}}}};
  Collected bad;
  CHECK(core::run("r", algebraic, nullptr, station, bad.emit(), nullptr, {}) == "failed");
  CHECK(std::ranges::any_of(bad.messages, [](const json& m) {
    return m["type"] == "node.state" && m["state"] == "failed" && (m["node"] == "a" || m["node"] == "b");
  }));
  CHECK(std::ranges::any_of(bad.messages, [](const json& m) {
    return m["type"] == "log" && m["text"].get<std::string>().find("algebraic loop") != std::string::npos;
  }));
}

TEST_CASE("an algebraic loop of stateless blocks is solved each pass; a block with state in one fails") {
  static const tk::Catalog catalog =
      tk::load_descriptor("domain = \"test\"\nimport = [\"base\", \"math\", \"board\"]\n", tk::builtins());
  const core::Station station{.engine = "test",
                              .catalog = &catalog,
                              .run = {.dt = 0.01, .duration = 0.05, .emit_every = 1, .real_time = false}};
  // y = 2 (r - y), r = 1: y = 2/3. The monitor sits outside the loop, after it.
  const json loop = {{"nodes",
                      {{{"id", "r"}, {"type", "constant"}, {"params", {{"value", 1.0}}}},
                       {{"id", "e"}, {"type", "sum"}, {"params", {{"signs", "+-"}}}},
                       {{"id", "k"}, {"type", "gain"}, {"params", {{"k", 2.0}}}},
                       {{"id", "plot"}, {"type", "graph"}}}},
                     {"edges",
                      {{{"from", {"r", "y"}}, {"to", {"e", "a"}}},
                       {{"from", {"k", "y"}}, {"to", {"e", "b"}}},
                       {{"from", {"e", "y"}}, {"to", {"k", "u"}}},
                       {{"from", {"k", "y"}}, {"to", {"plot", "in"}}}}}};
  Collected out;
  REQUIRE(core::run("r", loop, nullptr, station, out.emit(), nullptr, {}) == "done");
  CHECK_THAT(out.last_signal("plot"), WithinAbs(2.0 / 3.0, 1e-9));

  // A PD controller keeps its last error: it can't be called again within a pass.
  const json stateful = {
      {"nodes", {{{"id", "c"}, {"type", "pd"}}, {{"id", "k"}, {"type", "gain"}, {"params", {{"k", 0.5}}}}}},
      {"edges", {{{"from", {"c", "u"}}, {"to", {"k", "u"}}}, {{"from", {"k", "y"}}, {"to", {"c", "e"}}}}}};
  Collected bad;
  const core::Station rig_station{.engine = "test", .catalog = &rig::catalog(), .run = station.run};
  CHECK(core::run("r", stateful, nullptr, rig_station, bad.emit(), nullptr, {}) == "failed");
  CHECK(std::ranges::any_of(bad.messages, [](const json& m) {
    return m["type"] == "log" && m["text"].get<std::string>().find("keeps state") != std::string::npos;
  }));
}

TEST_CASE("a delay gives its input from n clock steps ago, any value") {
  const json graph = {
      {"nodes",
       {{{"id", "clock"}, {"type", "clock"}},
        {{"id", "d"}, {"type", "delay"}, {"params", {{"steps", 3.0}, {"initial", -1.0}}}},
        {{"id", "plot"}, {"type", "graph"}}}},
      {"edges", {{{"from", {"clock", "t"}}, {"to", {"d", "u"}}}, {{"from", {"d", "y"}}, {"to", {"plot", "in"}}}}}};
  const core::Station station{.engine = "test",
                              .catalog = &rig::catalog(),
                              .run = {.dt = 0.1, .duration = 1, .emit_every = 1, .real_time = false}};
  Collected out;
  REQUIRE(core::run("r", graph, nullptr, station, out.emit(), nullptr, {}) == "done");
  std::vector<double> v;
  for (const auto& m : out.messages)
    if (m["type"] == "signal") v.push_back(m["v"]);
  REQUIRE(v.size() == 11);
  CHECK(v[0] == -1.0);
  CHECK(v[2] == -1.0);
  CHECK_THAT(v[3], WithinAbs(0.0, 1e-12));  // t = 0, three steps late
  CHECK_THAT(v[10], WithinAbs(0.7, 1e-12));  // t = 1.0 shows t = 0.7
}

TEST_CASE("session reports toolkits in hello and triggers restart handler on station.restart") {
  const core::Station station{.engine = "test", .catalog = &rig::catalog(), .run = {.real_time = false}};
  std::vector<json> sent;
  std::mutex mutex;
  bool restarted = false;
  core::set_restart_handler([&] { restarted = true; });
  {
    core::Session session(station, [&](const std::string& text) {
      std::lock_guard lock(mutex);
      receive(sent, text);
    });
    REQUIRE_FALSE(sent.empty());
    CHECK(sent.front()["type"] == "hello");
    if (sent.front().contains("toolkits")) {
      CHECK(sent.front()["toolkits"].is_array());
    }
    session.on_message(R"({"type": "station.restart"})");
    for (int i = 0; i < 50 && !restarted; ++i) {
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
  }
  core::set_restart_handler(nullptr);
  CHECK(restarted);
  CHECK(std::ranges::any_of(sent,
                            [](const json& m) { return m["type"] == "log" && m["text"] == "restarting station…"; }));
}

// --- Tunable variables (#75)

namespace {

const tk::Catalog& tune_catalog() {
  static const tk::Catalog catalog = tk::load_descriptor(R"(domain = "tune"
import = ["base", "math", "control", "board"]
[[variables]]
name = "g"
value = 2
max = 10
tunable = true
[[variables]]
name = "h"
value = 3
[graph]
nodes = [
  { id = "one", type = "constant", params = { value = 1 } },
  { id = "live", type = "variable", params = { name = "g" } },
  { id = "held", type = "variable", params = { name = "h" } },
  { id = "gain", type = "gain", params = { k = { var = "g" } } },
  { id = "pid", type = "test_pid", params = { kp = { var = "g" } } },
  { id = "lag", type = "lag", params = { tau = { var = "g" } } },
  { id = "see-live", type = "display" }, { id = "see-held", type = "display" },
  { id = "see-gain", type = "display" }, { id = "see-pid", type = "display" },
]
edges = [
  { from = ["live", "y"], to = ["see-live", "in"] }, { from = ["held", "y"], to = ["see-held", "in"] },
  { from = ["one", "y"], to = ["gain", "u"] }, { from = ["gain", "y"], to = ["see-gain", "in"] },
  { from = ["one", "y"], to = ["pid", "e"] }, { from = ["pid", "u"], to = ["see-pid", "in"] },
  { from = ["one", "y"], to = ["lag", "u"] },
]
)",
                                                         rig::registry());
  return catalog;
}

json tuned_list(double g, double h) {
  return json::array({{{"name", "g"}, {"type", "number"}, {"value", g}, {"max", 10}, {"tunable", true}},
                      {{"name", "h"}, {"type", "number"}, {"value", h}}});
}

}  // namespace

TEST_CASE("a matrix variable reaches the Variable block and a bound matrix param as a matrix, Julix's too") {
  static const tk::Catalog catalog = tk::load_descriptor(R"(domain = "rows"
import = ["base", "math", "board"]
[[variables]]
name = "M"
type = "matrix"
value = "5 6; 7 8"
[graph]
nodes = [
  { id = "read", type = "variable", params = { name = "M" } },
  { id = "bound", type = "matrix_constant", params = { values = { var = "M" } } },
  { id = "julix", type = "variable", params = { name = "A" } },
  { id = "det-read", type = "determinant" }, { id = "det-julix", type = "determinant" },
  { id = "see-read", type = "display" }, { id = "see-bound", type = "display" }, { id = "see-julix", type = "display" },
]
edges = [
  { from = ["read", "y"], to = ["det-read", "a"] }, { from = ["det-read", "det"], to = ["see-read", "in"] },
  { from = ["bound", "y"], to = ["see-bound", "in"] },
  { from = ["julix", "y"], to = ["det-julix", "a"] }, { from = ["det-julix", "det"], to = ["see-julix", "in"] },
]
)",
                                                         rig::registry());
  const core::Station station{.engine = "test",
                              .catalog = &catalog,
                              .run = {.dt = 0.01, .duration = 0.05, .emit_every = 1, .real_time = false}};
  // Julix's A, under the flow's own (as Session::with_live adds it): its rows as Julix sends them
  const json vars = tk::with_live(json::parse(catalog.variables),
                                  json::array({{{"name", "A"}, {"type", "matrix"}, {"value", "1.0 2.0; 3.0 4.0"}}}));
  const json graph = tk::resolve_graph(json::parse(catalog.graph), catalog, tk::Variables(vars));
  Collected out;
  REQUIRE(core::run("r", graph, nullptr, station, out.emit(), nullptr, {}, nullptr, vars) == "done");
  // the Variable block's matrix is a matrix to a matrix block (it was its text, which a Determinant refused)
  CHECK_THAT(out.last_signal("see-read"), Catch::Matchers::WithinAbs(-2.0, 1e-9));
  CHECK_THAT(out.last_signal("see-julix"), Catch::Matchers::WithinAbs(-2.0, 1e-9));
  json bound;
  for (const auto& m : out.messages)
    if (m["type"] == "signal" && m["node"] == "see-bound") bound = m["v"];
  CHECK(bound == "2 × 2 matrix: 5, 6; 7, 8");
}

TEST_CASE("a tunable variable reaches the Variable block and bound params during a run; the rest stay") {
  const auto& catalog = tune_catalog();
  const core::Station station{
      .engine = "test", .catalog = &catalog, .run = {.dt = 0.01, .duration = 1, .emit_every = 1, .real_time = false}};
  const json graph = json::parse(catalog.graph);
  const json start = json::parse(catalog.variables);
  int calls = 0;
  const auto change = [&](json list) {
    return core::VariablesNow([&calls, list] { return ++calls == 30 ? std::optional<json>(list) : std::nullopt; });
  };
  auto warnings = [](const Collected& out) {
    std::string all;
    for (const auto& m : out.messages)
      if (m["type"] == "log" && m["level"] == "warn") all += m["text"].get<std::string>() + "\n";
    return all;
  };
  SECTION("without a change, a variable is constant for the run") {
    Collected out;
    CHECK(core::run("r", graph, nullptr, station, out.emit(), nullptr, {}, nullptr, start) == "done");
    CHECK(out.last_signal("see-live") == 2.0);
    CHECK(out.last_signal("see-held") == 3.0);
    CHECK(out.last_signal("see-gain") == 2.0);
    CHECK(out.last_signal("see-pid") == 2.0);
  }
  SECTION("g is tunable: its Variable block, a stateless block (made again) and a PID (set_param) follow; h does not") {
    Collected out;
    CHECK(core::run("r", graph, nullptr, station, out.emit(), nullptr, {}, nullptr, start, change(tuned_list(5, 9))) ==
          "done");
    CHECK(out.last_signal("see-live") == 5.0);
    CHECK(out.last_signal("see-held") == 3.0);
    CHECK(out.last_signal("see-gain") == 5.0);
    CHECK(out.last_signal("see-pid") == 5.0);
    // a Lag has state and takes no live change: told once, and it keeps tau
    const auto told = warnings(out);
    CHECK_THAT(told, ContainsSubstring("lag.tau changes with the next run"));
    CHECK(std::ranges::count(told, '\n') == 1);
  }
  SECTION("a value its range refuses is ignored, with a word") {
    Collected out;
    CHECK(core::run("r", graph, nullptr, station, out.emit(), nullptr, {}, nullptr, start, change(tuned_list(50, 3))) ==
          "done");
    CHECK(out.last_signal("see-live") == 2.0);
    CHECK_THAT(warnings(out), ContainsSubstring("variable change ignored"));
  }
  SECTION("a Variable block naming nothing fails the run, on the block") {
    json bad = graph;
    bad["nodes"][1]["params"]["name"] = "nope";
    Collected out;
    CHECK(core::run("r", bad, nullptr, station, out.emit(), nullptr, {}, nullptr, start) == "failed");
    CHECK(std::ranges::any_of(out.messages, [](const json& m) {
      return m["type"] == "log" && m["level"] == "error" && m.value("node", "") == "live" &&
             m["text"].get<std::string>().find("no variable called \"nope\"") != std::string::npos;
    }));
  }
}

TEST_CASE("variables.set during a run goes to the run, not to the scene") {
  const auto& catalog = tune_catalog();
  const core::Station station{.engine = "test",
                              .catalog = &catalog,
                              .run = {.dt = 0.01, .duration = 0.6, .emit_every = 1, .real_time = true, .speed = 1}};
  std::vector<json> sent;
  std::mutex mutex;
  core::Session session(station, [&](const std::string& text) {
    std::lock_guard lock(mutex);
    receive(sent, text);
  });
  session.on_message(R"({"type": "graph.run", "graph": )" + catalog.graph + "}");
  std::this_thread::sleep_for(std::chrono::milliseconds(150));
  session.on_message(R"({"type": "variables.set", "variables": )" + tuned_list(7, 9).dump() + "}");
  for (int i = 0; i < 500; ++i) {
    {
      std::lock_guard lock(mutex);
      if (sent.back()["type"] == "run.finished") break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  std::lock_guard lock(mutex);
  REQUIRE(sent.back()["type"] == "run.finished");
  double live = 0, held = 0;
  int scenes_after_start = 0;
  bool started = false;
  for (const auto& m : sent) {
    if (m["type"] == "run.started") started = true;
    if (started && m["type"] == "scene") ++scenes_after_start;
    if (m["type"] == "signal" && m["node"] == "see-live") live = m["v"];
    if (m["type"] == "signal" && m["node"] == "see-held") held = m["v"];
  }
  CHECK(live == 7.0);
  CHECK(held == 3.0);
  CHECK(scenes_after_start == 1);  // the run's own; the edit did not show the station again
}

TEST_CASE("a board Switch runs from its descriptor params and is sampled as a signal") {
  static const tk::Catalog catalog =
      tk::load_descriptor("domain = \"switches\"\nimport = [\"board\"]\n", tk::builtins());
  const core::Station station{
      .engine = "test", .catalog = &catalog, .run = {.dt = 0.01, .duration = 0.5, .emit_every = 1, .real_time = false}};
  const auto graph = [](const std::string& mode) {
    return json{{"nodes",
                 {{{"id", "sw"}, {"type", "switch"}, {"params", {{"mode", mode}, {"initial", false}}}},
                  {{"id", "d"}, {"type", "display"}}}},
                {"edges", {{{"from", {"sw", "y"}}, {"to", {"d", "in"}}}}}};
  };
  int calls = 0;
  SECTION("momentary: on while the control is held") {
    core::KeysNow keys = [&] { return ++calls > 10 ? tk::KeySet{"sw"} : tk::KeySet{}; };
    Collected out;
    CHECK(core::run("r", graph("momentary"), nullptr, station, out.emit(), keys, {}) == "done");
    CHECK(out.last_signal("sw") == 1.0);  // the Switch itself is an instrument
    CHECK(out.last_signal("d") == 1.0);
  }
  SECTION("toggle: one tap seen for a single pass flips it once") {
    core::KeysNow keys = [&] { return ++calls == 10 ? tk::KeySet{"sw"} : tk::KeySet{}; };
    Collected out;
    CHECK(core::run("r", graph("toggle"), nullptr, station, out.emit(), keys, {}) == "done");
    CHECK(out.last_signal("sw") == 1.0);
  }
}

TEST_CASE("a board Lamp runs from its descriptor params, is sampled as a signal and can stop a run") {
  static const tk::Catalog catalog =
      tk::load_descriptor("domain = \"lamps\"\nimport = [\"step\", \"signal\", \"board\"]\n", tk::builtins());
  const core::Station station{
      .engine = "test", .catalog = &catalog, .run = {.dt = 0.01, .duration = 0.5, .emit_every = 1, .real_time = false}};
  // sin(2π t) over half a second: above 0.9 only around t = 0.25, back near 0 at the end.
  const auto graph = [](const json& params) {
    return json{{"nodes", {{{"id", "wave"}, {"type", "sine"}}, {{"id", "lamp"}, {"type", "lamp"}, {"params", params}}}},
                {"edges", {{{"from", {"wave", "y"}}, {"to", {"lamp", "in"}}}}}};
  };
  const auto lamp_signals = [](const Collected& out) {
    std::vector<double> v;
    for (const auto& m : out.messages)
      if (m["type"] == "signal" && m["node"] == "lamp") v.push_back(m["v"]);
    return v;
  };
  SECTION("unlatched: on only while the wave is above the threshold") {
    Collected out;
    CHECK(core::run("r", graph({{"threshold", 0.9}, {"op", ">"}}), nullptr, station, out.emit(), nullptr, {}) ==
          "done");
    const auto v = lamp_signals(out);
    REQUIRE(v.size() > 10);
    CHECK(v.front() == 0.0);
    CHECK(std::ranges::find(v, 1.0) != v.end());
    CHECK(v.back() == 0.0);
  }
  SECTION("latched: stays on to the end of the run") {
    Collected out;
    CHECK(core::run("r", graph({{"threshold", 0.9}, {"op", ">"}, {"latch", true}}), nullptr, station, out.emit(),
                    nullptr, {}) == "done");
    CHECK(lamp_signals(out).front() == 0.0);
    CHECK(out.last_signal("lamp") == 1.0);
  }
  SECTION("below: the op chosen in the UI reaches the block") {
    Collected out;
    CHECK(core::run("r", graph({{"threshold", 0.9}, {"op", "<"}}), nullptr, station, out.emit(), nullptr, {}) ==
          "done");
    CHECK(lamp_signals(out).front() == 1.0);
    CHECK(out.last_signal("lamp") == 1.0);
  }
  SECTION("its output stops a Step flow when it trips") {
    json g = graph({{"threshold", 0.9}, {"op", ">"}});
    g["nodes"].push_back({{"id", "trip"}, {"type", "when"}});
    g["nodes"].push_back({{"id", "end"}, {"type", "stop"}});
    g["edges"].push_back({{"from", {"lamp", "y"}}, {"to", {"trip", "cond"}}});
    g["edges"].push_back({{"from", {"trip", "next"}}, {"to", {"end", "in"}}});
    Collected out;
    CHECK(core::run("r", g, nullptr, station, out.emit(), nullptr, {}) == "done");
    CHECK_THAT(logs(out).back(), ContainsSubstring("stopped by end"));
    CHECK(out.last_signal("lamp") == 1.0);  // the run ended while the lamp was lit
  }
}

TEST_CASE("commented out blocks are excluded from simulation and do not create cycles") {
  static const tk::Catalog catalog =
      tk::load_descriptor("domain = \"test\"\nimport = [\"math\", \"board\"]\n", tk::builtins());
  const core::Station station{
      .engine = "test", .catalog = &catalog, .run = {.dt = 0.01, .duration = 0.1, .emit_every = 1, .real_time = false}};

  // Loop a -> b -> a is an algebraic loop.
  const json loop_normal = {
      {"nodes",
       {{{"id", "a"}, {"type", "gain"}, {"params", {{"k", 2.0}}}},
        {{"id", "b"}, {"type", "gain"}, {"params", {{"k", 3.0}}}}}},
      {"edges", {{{"from", {"a", "y"}}, {"to", {"b", "u"}}}, {{"from", {"b", "y"}}, {"to", {"a", "u"}}}}}};
  core::StationObjects empty;
  CHECK(core::prepare_graph(loop_normal, catalog, empty).loops.size() == 1);

  // With block 'a' commented out (mode = "out"), no cycle error occurs and b receives default 0.0.
  const json loop_commented = {
      {"nodes",
       {{{"id", "a"}, {"type", "gain"}, {"params", {{"k", 2.0}}}, {"commented", true}, {"comment_mode", "out"}},
        {{"id", "b"}, {"type", "gain"}, {"params", {{"k", 3.0}}}},
        {{"id", "disp"}, {"type", "display"}}}},
      {"edges",
       {{{"from", {"a", "y"}}, {"to", {"b", "u"}}},
        {{"from", {"b", "y"}}, {"to", {"a", "u"}}},
        {{"from", {"b", "y"}}, {"to", {"disp", "in"}}}}}};
  const auto g = core::prepare_graph(loop_commented, catalog, empty);
  CHECK(std::ranges::find(g.order, "a") == g.order.end());
  CHECK(std::ranges::find(g.order, "b") != g.order.end());

  Collected out;
  CHECK(core::run("r", loop_commented, nullptr, station, out.emit(), nullptr, {}) == "done");
  CHECK(out.last_signal("disp") == 0.0);
}

TEST_CASE("comment through passes signal values directly through to output ports") {
  static const tk::Catalog catalog =
      tk::load_descriptor("domain = \"test\"\nimport = [\"base\", \"math\", \"board\"]\n", tk::builtins());
  const core::Station station{
      .engine = "test", .catalog = &catalog, .run = {.dt = 0.01, .duration = 0.1, .emit_every = 1, .real_time = false}};

  // Number 42.0 -> Gain (k = 5, commented through) -> Display
  const json graph = {
      {"nodes",
       {{{"id", "num"}, {"type", "constant"}, {"params", {{"value", 42.0}}}},
        {{"id", "g"}, {"type", "gain"}, {"params", {{"k", 5.0}}}, {"commented", true}, {"comment_mode", "through"}},
        {{"id", "disp"}, {"type", "display"}}}},
      {"edges", {{{"from", {"num", "y"}}, {"to", {"g", "u"}}}, {{"from", {"g", "y"}}, {"to", {"disp", "in"}}}}}};

  Collected out;
  CHECK(core::run("r", graph, nullptr, station, out.emit(), nullptr, {}) == "done");
  // Gain is bypassed, so input 42.0 passes straight through instead of 42 * 5 = 210.
  CHECK(out.last_signal("disp") == 42.0);
}

TEST_CASE("step block comment through immediately bypasses to next step output") {
  static const tk::Catalog catalog = tk::load_descriptor("domain = \"test\"\nimport = [\"step\"]\n", tk::builtins());
  const core::Station station{
      .engine = "test", .catalog = &catalog, .run = {.dt = 0.1, .duration = 2.0, .emit_every = 1, .real_time = false}};

  // start -> wait (10s, bypassed) -> stop
  const json graph = {
      {"nodes",
       {{{"id", "start"}, {"type", "start"}},
        {{"id", "w"},
         {"type", "wait"},
         {"params", {{"seconds", 10.0}}},
         {"commented", true},
         {"comment_mode", "through"}},
        {{"id", "stop"}, {"type", "stop"}}}},
      {"edges",
       {{{"from", {"start", "next"}}, {"to", {"w", "in"}}}, {{"from", {"w", "next"}}, {"to", {"stop", "in"}}}}}};

  Collected out;
  CHECK(core::run("r", graph, nullptr, station, out.emit(), nullptr, {}) == "done");
  bool stopped_by_stop = false;
  for (const auto& m : out.messages) {
    if (m.value("type", "") == "log" && m.value("text", "").find("stopped by stop") != std::string::npos) {
      stopped_by_stop = true;
    }
  }
  CHECK(stopped_by_stop);
}

// --- Blocks write variables (#166)

namespace {

// Sets g to its `target` param's variable each step from the 10th: the way an autotuner would.
// It also tries what must be refused, and reads g back.
class Tuner final : public tk::Block {
 public:
  Tuner(const tk::Values&, const tk::Config& config) : target(config.at("target")) {}
  tk::Values step(const tk::Context& ctx, const tk::Values&) override {
    seen = ctx.variable("g") ? std::get<double>(*ctx.variable("g")) : -1;
    if (++n == 10) {
      CHECK(ctx.set_variable(target, 4.0));
      CHECK_FALSE(ctx.set_variable("h", 1.0));  // not tunable
      CHECK_FALSE(ctx.set_variable("twice", 1.0));  // a formula
      CHECK_FALSE(ctx.set_variable("nope", 1.0));  // unknown
      CHECK_FALSE(ctx.set_variable(target, 99.0));  // above its max
      CHECK_FALSE(ctx.set_variable(target, "text"));  // wrong type
      reads_before_commit = std::get<double>(*ctx.variable("g"));
    }
    return {{"y", seen}};
  }
  std::string target;
  int n = 0;
  double seen = 0;
  inline static double reads_before_commit = 0;
};

const tk::Catalog& writer_catalog() {
  static const tk::Registry registry = [] {
    tk::Registry r = tk::builtins();
    r.add(tk::define_block<Tuner>("tune", {.type = "tuner",
                                           .label = "Tuner",
                                           .outputs = {{"y"}},
                                           .params = {{.id = "target", .type = "variable", .default_text = "g"}}}));
    return r;
  }();
  static const tk::Catalog catalog = tk::load_descriptor(R"(domain = "tune"
import = ["base", "math", "board"]
[[variables]]
name = "g"
value = 2
max = 10
tunable = true
[[variables]]
name = "h"
value = 3
[[variables]]
name = "twice"
expr = "g * 2"
[graph]
nodes = [
  { id = "tuner", type = "tuner" },
  { id = "live", type = "variable", params = { name = "g" } },
  { id = "gain", type = "gain", params = { k = { var = "g" } } },
  { id = "one", type = "constant", params = { value = 1 } },
  { id = "see-seen", type = "display" }, { id = "see-live", type = "display" }, { id = "see-gain", type = "display" },
]
edges = [
  { from = ["tuner", "y"], to = ["see-seen", "in"] }, { from = ["live", "y"], to = ["see-live", "in"] },
  { from = ["one", "y"], to = ["gain", "u"] }, { from = ["gain", "y"], to = ["see-gain", "in"] },
]
)",
                                                         registry);
  return catalog;
}

}  // namespace

TEST_CASE(
    "a block sets a tunable variable: applied at the end of the pass, formulas and bound params follow, the UI is told") {
  const auto& catalog = writer_catalog();
  const core::Station station{
      .engine = "test", .catalog = &catalog, .run = {.dt = 0.01, .duration = 1, .emit_every = 1, .real_time = false}};
  Collected out;
  CHECK(core::run("r", json::parse(catalog.graph), nullptr, station, out.emit(), nullptr, {}, nullptr,
                  json::parse(catalog.variables)) == "done");
  CHECK(Tuner::reads_before_commit == 2.0);  // not yet: the pass finishes with the old value
  CHECK(out.last_signal("see-seen") == 4.0);  // the next pass reads the new one
  CHECK(out.last_signal("see-live") == 4.0);
  CHECK(out.last_signal("see-gain") == 4.0);  // a param bound to it follows
  const auto patches =
      std::ranges::count_if(out.messages, [](const json& m) { return m["type"] == "variables.patch"; });
  REQUIRE(patches == 1);
  const auto patch = std::ranges::find_if(out.messages, [](const json& m) { return m["type"] == "variables.patch"; });
  CHECK(patch->at("values") == json({{"g", 4.0}, {"twice", 8.0}}));
  // each refusal warned once, on the block
  int warned = 0;
  for (const auto& m : out.messages)
    if (m["type"] == "log" && m["level"] == "warn" && m.value("node", "") == "tuner") ++warned;
  CHECK(warned == 5);
}

TEST_CASE("a variable a block set during a run is what the session starts the next run from") {
  const auto& catalog = writer_catalog();
  const core::Station station{
      .engine = "test", .catalog = &catalog, .run = {.dt = 0.01, .duration = 0.3, .emit_every = 1, .real_time = false}};
  std::vector<json> sent;
  std::mutex mutex;
  core::Session session(station, [&](const std::string& text) {
    std::lock_guard lock(mutex);
    receive(sent, text);
  });
  const auto finished = [&](int count) {
    for (int i = 0; i < 500; ++i) {
      {
        std::lock_guard lock(mutex);
        if (std::ranges::count_if(sent, [](const json& m) { return m["type"] == "run.finished"; }) >= count) return;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
  };
  session.on_message(R"({"type": "graph.run", "graph": )" + catalog.graph + "}");
  finished(1);
  session.on_message(R"({"type": "graph.run", "graph": )" + catalog.graph + "}");
  finished(2);
  std::lock_guard lock(mutex);
  // the second run starts from the tuned g = 4: its first Variable sample reads 4
  bool second = false;
  double first_live = 0;
  int runs = 0;
  for (const auto& m : sent) {
    if (m["type"] == "run.started") second = ++runs == 2;
    if (second && m["type"] == "signal" && m["node"] == "see-live") {
      first_live = m["v"];
      break;
    }
  }
  CHECK(first_live == 4.0);
}

TEST_CASE("a fast run's samples go out in signals batches, in order, none after the run ends") {
  const auto& catalog = writer_catalog();
  const core::Station station{.engine = "test",
                              .catalog = &catalog,
                              .run = {.dt = 0.0001, .duration = 2.0, .emit_every = 1, .real_time = false}};
  std::vector<json> raw;
  std::mutex mutex;
  core::Session session(station, [&](const std::string& text) {
    std::lock_guard lock(mutex);
    raw.push_back(json::parse(text));
  });
  session.on_message(R"({"type": "graph.run", "graph": )" + catalog.graph + "}");
  for (int i = 0; i < 1000; ++i) {
    {
      std::lock_guard lock(mutex);
      if (std::ranges::any_of(raw, [](const json& m) { return m["type"] == "run.finished"; })) break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  std::lock_guard lock(mutex);
  std::size_t batches = 0, samples = 0;
  bool ended = false, after = false;
  double last_t = -1;
  bool ordered = true;
  for (const auto& m : raw) {
    if (m["type"] == "run.finished") ended = true;
    const bool batch = m["type"] == "signals";
    if (batch) ++batches;
    if (batch || m["type"] == "signal") {
      after = after || ended;
      for (const auto& s : batch ? m["list"] : json::array({m})) {
        ++samples;
        if (s["node"] == "see-live") {
          ordered = ordered && s["t"].get<double>() >= last_t;
          last_t = s["t"].get<double>();
        }
      }
    }
  }
  CHECK(ended);
  CHECK(batches > 0);  // 20,000 passes can't each be a message
  CHECK(batches * 10 < samples);
  CHECK(ordered);
  CHECK_FALSE(after);
}

namespace {

// A spring Model (rig.hpp) plotted by a graph: x = cos t from x0 = 1, k = 1.
struct Trace {
  std::vector<double> t, x;
  std::vector<json> logs, messages;
};
// The rig's blocks and objects, with base's (Interval) too.
const tk::Catalog& spring_catalog() {
  static const tk::Catalog catalog = tk::load_descriptor(
      "domain = \"rig\"\nimport = [\"base\", \"board\", \"control\", \"math\", \"signal\"]\n", rig::registry());
  return catalog;
}
// `nodes` and `edges`: more of the graph, beside the spring and its graph `g`.
Trace spring_run(const json& settings, const json& nodes = json::array(), const json& edges = json::array()) {
  Collected out;
  const json station = {{"objects", {{{"id", "spring-1"}, {"type", "spring"}, {"props", {{"k", 1}, {"x0", 1}}}}}}};
  json graph = {{"nodes", {{{"id", "spring-1"}, {"type", "spring"}}, {{"id", "g"}, {"type", "graph"}}}},
                {"edges", {{{"from", {"spring-1", "x"}}, {"to", {"g", "in"}}}}}};
  for (const auto& n : nodes) graph["nodes"].push_back(n);
  for (const auto& e : edges) graph["edges"].push_back(e);
  const core::Station spec{.engine = "test", .catalog = &spring_catalog(), .run = {.duration = 10, .real_time = false}};
  REQUIRE(core::run("r", graph, station, spec, out.emit(), nullptr, {}, settings) == "done");
  Trace trace;
  trace.messages = out.messages;
  for (const auto& m : out.messages) {
    if (m["type"] == "signal" && m["node"] == "g") {
      trace.t.push_back(m["t"]);
      trace.x.push_back(m["v"]);
    }
    if (m["type"] == "log") trace.logs.push_back(m);
  }
  return trace;
}
double worst_error(
    const Trace& trace, const std::function<double(double)>& exact = [](double t) { return std::cos(t); }) {
  double worst = 0;
  for (std::size_t i = 0; i < trace.t.size(); ++i) worst = std::max(worst, std::abs(trace.x[i] - exact(trace.t[i])));
  return worst;
}
bool on_the_clock(const Trace& trace) {
  return std::ranges::all_of(trace.t, [](double t) { return std::abs(t * 100 - std::round(t * 100)) < 1e-6; });
}

}  // namespace

TEST_CASE("a run on an adaptive solver samples at its steps: the tolerance shows in the trace") {
  // max_step 0: automatic, a fiftieth of the run (0.2 s), as Simulink's.
  const auto capped = spring_run({{"solver", "rk45"}, {"solver_options", {{"rtol", 1e-2}, {"atol", 1e-4}}}});
  CHECK(capped.t.size() >= 50);
  CHECK(capped.t.size() < 60);
  const auto loose =
      spring_run({{"solver", "rk45"}, {"solver_options", {{"rtol", 1e-2}, {"atol", 1e-4}, {"max_step", 10}}}});
  const auto tight =
      spring_run({{"solver", "rk45"}, {"solver_options", {{"rtol", 1e-9}, {"atol", 1e-12}, {"max_step", 10}}}});
  INFO("loose: " << loose.t.size() << " samples, error " << worst_error(loose) << "; tight: " << tight.t.size()
                 << " samples, error " << worst_error(tight));
  // The graph has a sample per step the solver took (every pass, not every emit_every-th): few
  // and coarse at a loose tolerance, many and exact at a tight one.
  CHECK(loose.t.size() < capped.t.size());
  CHECK(tight.t.size() > 5 * loose.t.size());
  CHECK(worst_error(loose) > 1e-3);
  CHECK(worst_error(tight) < 1e-6);
  CHECK(loose.t.back() == 10);  // it still ends at the run's end
  CHECK(std::ranges::is_sorted(loose.t));
  // Off the clock grid: the steps are the solver's own.
  CHECK(std::ranges::any_of(loose.t, [](double t) { return std::abs(t * 100 - std::round(t * 100)) > 1e-6; }));

  // A fixed-step solver keeps the clock: every 0.01 s, the same however tight the tolerance.
  const auto fixed = spring_run({{"solver", "rk4"}, {"solver_options", {{"rtol", 1e-2}}}});
  const auto fixed_tight = spring_run({{"solver", "rk4"}, {"solver_options", {{"rtol", 1e-9}}}});
  CHECK(fixed.t.size() == 1001);
  CHECK(fixed.x == fixed_tight.x);
  CHECK(worst_error(fixed) < 1e-8);
  // max_step bounds the adaptive steps.
  const auto bounded = spring_run({{"solver", "rk45"}, {"solver_options", {{"rtol", 1e-2}, {"max_step", 0.05}}}});
  CHECK(bounded.t.size() >= 200);
}

TEST_CASE("the Console says when no station object follows the solver settings") {
  Collected out;
  const core::Station station{
      .engine = "test", .catalog = &rig::catalog(), .run = {.duration = 0.1, .real_time = false}};
  const auto warned = [&] {
    return std::ranges::any_of(out.messages, [](const json& m) {
      return m["type"] == "log" &&
             m.value("text", "").find("the solver settings change nothing here") != std::string::npos;
    });
  };
  // The rig's slider steps itself (x += v·dt): rk45 can't reach it.
  core::run("r", starter_graph(), starter_station(), station, out.emit(), nullptr, {}, {{"solver", "rk45"}});
  CHECK(warned());
  out.messages.clear();
  core::run("r", starter_graph(), starter_station(), station, out.emit(), nullptr, {});  // nothing asked: nothing said
  CHECK_FALSE(warned());
  // A spring is a Model: the solver advances it, so nothing to say.
  CHECK(std::ranges::none_of(spring_run({{"solver", "rk45"}}).logs, [](const json& m) {
    return m.value("text", "").find("the solver settings change nothing") != std::string::npos;
  }));
}

TEST_CASE("run.finished says how the solver took part, for Run settings") {
  const auto integrated = [](const std::vector<json>& messages) {
    const auto done = std::ranges::find_if(messages, [](const json& m) { return m["type"] == "run.finished"; });
    REQUIRE(done != messages.end());
    return done->value("integrated", std::string("(absent)"));
  };
  // the rig's slider steps itself: nothing for the solver
  Collected out;
  const core::Station station{
      .engine = "test", .catalog = &rig::catalog(), .run = {.duration = 0.1, .real_time = false}};
  core::run("r", starter_graph(), starter_station(), station, out.emit(), nullptr, {}, {{"solver", "rk45"}});
  CHECK(integrated(out.messages) == "none");
  // a spring Model: rk45's own steps; rk4's, or rk45 beside a discrete PD, at the clock
  CHECK(integrated(spring_run({{"solver", "rk45"}}).messages) == "solver");
  CHECK(integrated(spring_run({{"solver", "rk4"}}).messages) == "clock");
  CHECK(integrated(spring_run({{"solver", "rk45"}}, json::array({{{"id", "pd"}, {"type", "pd"}}}),
                              json::array({{{"from", {"spring-1", "x"}}, {"to", {"pd", "e"}}},
                                           {{"from", {"pd", "u"}}, {"to", {"spring-1", "force"}}}}))
                       .messages) == "clock");
}

TEST_CASE("a feedback loop through a block keeps the clock step on an adaptive solver") {
  // The rig's PD on x drives the spring's force. P: x'' = -1.5x, x = cos(√1.5 t). D: x'' = -0.5x' - x,
  // ζ = 0.25. A block holds its output for a whole step, so the step stays the clock step: the loop
  // is as accurate on rk45 or cvode as on rk4 (the clock step sizes its error), never 20× worse.
  const auto loop = [](double kp, double kd) {
    return std::pair{json::array({{{"id", "pd"}, {"type", "pd"}, {"params", {{"kp", kp}, {"kd", kd}}}}}),
                     json::array({{{"from", {"spring-1", "x"}}, {"to", {"pd", "e"}}},
                                  {{"from", {"pd", "u"}}, {"to", {"spring-1", "force"}}}})};
  };
  const double wd = std::sqrt(1 - 0.0625);
  const auto p_exact = [](double t) { return std::cos(std::sqrt(1.5) * t); };
  const auto d_exact = [wd](double t) {
    return std::exp(-0.25 * t) * (std::cos(wd * t) + 0.25 / wd * std::sin(wd * t));
  };
  for (const auto& [kp, kd, exact] :
       {std::tuple<double, double, std::function<double(double)>>{-0.5, 0, p_exact}, {0, -0.5, d_exact}}) {
    const auto [nodes, edges] = loop(kp, kd);
    const double reference = worst_error(spring_run({{"solver", "rk4"}}, nodes, edges), exact);
    // the Console says why rk45 keeps the clock here
    CHECK(std::ranges::any_of(spring_run({{"solver", "rk45"}}, nodes, edges).logs, [](const json& m) {
      return m.value("text", "") ==
             "sample times: continuous, at rk45's steps: spring-1; discrete, every 0.01 s (rk45's steps stop at each): PD";
    }));
    CHECK(
        std::ranges::any_of(spring_run({{"solver", "rk45"}}).logs, [](const json& m) {  // Model-only: nothing discrete
          return m.value("text", "") == "sample times: continuous, at rk45's steps: spring-1";
        }));
    for (const std::string solver : {"rk45", "cvode", "ida"}) {
      if (std::ranges::find(tk::solve::names(), solver) == tk::solve::names().end()) continue;
      for (const double rtol : {1e-3, 1e-6, 1e-9}) {
        const auto run =
            spring_run({{"solver", solver}, {"solver_options", {{"rtol", rtol}, {"atol", rtol * 1e-3}}}}, nodes, edges);
        INFO(solver << " kp " << kp << " kd " << kd << " rtol " << rtol << ": error " << worst_error(run, exact)
                    << ", rk4 " << reference);
        CHECK(run.t.size() == 1001);
        CHECK(on_the_clock(run));
        // cvode and ida start afresh at each hit the PD's output changes (a BDF's history is no history
        // across a jump): at a loose rtol, their low-order start costs some accuracy
        CHECK(worst_error(run, exact) < 1.5 * reference + (solver == "rk45" ? 10 : 100) * rtol);
      }
    }
  }
}

TEST_CASE("blocks beside an adaptive Model keep the clock, and dt is the step since their last pass") {
  // A PD reading x (its D term (e - prev) / dt) and a 50 ms Interval, off the spring's loop: they
  // still need an even clock, so the run keeps it, and dt is what passed since the last pass.
  const json nodes = json::array({{{"id", "pd"}, {"type", "pd"}, {"params", {{"kp", 0}, {"kd", 1}}}},
                                  {{"id", "dx"}, {"type", "graph"}},
                                  {{"id", "tick"}, {"type", "interval"}, {"params", {{"interval", 50}}}},
                                  {{"id", "ticks"}, {"type", "graph"}}});
  const json edges = json::array({{{"from", {"spring-1", "x"}}, {"to", {"pd", "e"}}},
                                  {{"from", {"pd", "u"}}, {"to", {"dx", "in"}}},
                                  {{"from", {"tick", "y"}}, {"to", {"ticks", "in"}}}});
  const auto run = spring_run({{"solver", "rk45"}, {"solver_options", {{"rtol", 1e-3}}}}, nodes, edges);
  CHECK(run.t.size() == 1001);
  CHECK(on_the_clock(run));
  double worst = 0;
  int pulses = 0;
  for (const auto& m : run.messages) {
    if (m["type"] != "signal") continue;
    const double t = m["t"];
    if (m["node"] == "dx" && t > 0.05)
      worst = std::max(worst, std::abs(m["v"].get<double>() + std::sin(t - 0.005)));  // Δx/Δt ≈ x'(t - dt/2)
    if (m["node"] == "ticks" && m["v"].get<double>() > 0.5) ++pulses;
  }
  CHECK(worst < 1e-4);
  CHECK(pulses >= 195);  // one every 50 ms for 10 s
  CHECK(pulses <= 202);
}

TEST_CASE("a block on the auto solver follows the run's solver: no 'changes nothing' note") {
  Collected out;
  const core::Station station{
      .engine = "test", .catalog = &rig::catalog(), .run = {.duration = 0.1, .real_time = false}};
  json graph = starter_graph();
  graph["nodes"].push_back({{"id", "lag-1"}, {"type", "lag"}});
  graph["edges"].push_back({{"from", {"slider-1", "x"}}, {"to", {"lag-1", "u"}}});
  core::run("r", graph, starter_station(), station, out.emit(), nullptr, {}, {{"solver", "euler"}});
  CHECK(std::ranges::none_of(out.messages, [](const json& m) {
    return m["type"] == "log" && m.value("text", "").find("the solver settings change nothing") != std::string::npos;
  }));
}

TEST_CASE("a run goes as fast as it can by default; a flow with an interactive block runs live") {
  CHECK(core::RunSettings{}.speed == 0);
  const core::Station station{.engine = "test", .catalog = &rig::catalog(), .run = {.duration = 0.5}};
  const auto timed = [&](const json& graph) {
    Collected out;
    const auto start = std::chrono::steady_clock::now();
    REQUIRE(core::run("r", graph, starter_station(), station, out.emit(), nullptr, {}) == "done");
    return std::pair{std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count(), out};
  };
  // The starter (a PD loop): 0.5 s of sim time at once, and no run.speed.
  const auto [fast, quiet] = timed(starter_graph());
  CHECK(fast < 0.25);
  CHECK(std::ranges::none_of(quiet.messages, [](const json& m) { return m["type"] == "run.speed"; }));
  // With a Switch someone may flip: in real time, and the UI hears why.
  json keyed = starter_graph();
  keyed["nodes"].push_back({{"id", "switch-1"}, {"type", "switch"}});
  const auto [live, said] = timed(keyed);
  CHECK(live > 0.4);
  CHECK(
      std::ranges::any_of(said.messages, [](const json& m) { return m["type"] == "run.speed" && m["speed"] == 1.0; }));
  CHECK(std::ranges::any_of(said.messages, [](const json& m) {
    return m["type"] == "log" &&
           m.value("text", "").find("running live, in real time: the flow has interactive blocks (Switch)") == 0;
  }));
  // …unless it is commented out.
  keyed["nodes"].back()["commented"] = true;
  CHECK(timed(keyed).first < 0.25);
}

TEST_CASE("at max, a Speaker, a tunable variable or a run without end runs live") {
  const auto said = [](const std::vector<json>& messages, const std::string& why) {
    return std::ranges::any_of(messages, [](const json& m) { return m["type"] == "run.speed" && m["speed"] == 1.0; }) &&
           std::ranges::any_of(messages, [&](const json& m) {
             return m["type"] == "log" && m.value("text", "") == "running live, in real time: " + why;
           });
  };
  const core::Station station{.engine = "test", .catalog = &rig::catalog(), .run = {.duration = 0.3}};
  {  // heard as it plays
    Collected out;
    json graph = starter_graph();
    graph["nodes"].push_back({{"id", "speaker-1"}, {"type", "speaker"}});
    REQUIRE(core::run("r", graph, starter_station(), station, out.emit(), nullptr, {}) == "done");
    CHECK(said(out.messages, "the flow has interactive blocks (Speaker)"));
  }
  {  // tuned from the Variables card as it runs
    Collected out;
    const json variables = json::array({{{"name", "k"}, {"type", "number"}, {"value", 1}, {"tunable", true}}});
    REQUIRE(core::run("r", starter_graph(), starter_station(), station, out.emit(), nullptr, {}, nullptr, variables) ==
            "done");
    CHECK(said(out.messages, "the flow has tunable variables (k)"));
  }
  {  // until cancelled: paced, not a stream without end
    Collected out;
    const core::Station forever{.engine = "test", .catalog = &rig::catalog(), .run = {.duration = 0}};
    std::stop_source stop;
    std::jthread cancel([&] {
      std::this_thread::sleep_for(std::chrono::milliseconds(300));
      stop.request_stop();
    });
    REQUIRE(core::run("r", starter_graph(), starter_station(), forever, out.emit(), nullptr, stop.get_token()) ==
            "cancelled");
    CHECK(said(out.messages, "it runs until cancelled"));
    double last = 0;
    for (const auto& m : out.messages)
      if (m["type"] == "signal") last = m["t"];
    CHECK(last < 1);  // about 0.3 s of sim time in 0.3 s, not hundreds
  }
}

TEST_CASE("a run at max keeps the Station's motion: a scene.patch per 1/30 s of sim time, stamped") {
  const core::Station station{.engine = "test", .catalog = &rig::catalog(), .run = {.duration = 2, .real_time = true}};
  std::vector<json> sent;
  std::mutex mutex;
  core::Session session(station, [&](const std::string& text) {
    std::lock_guard lock(mutex);
    receive(sent, text);
  });
  session.on_message(R"({"type": "graph.run", "graph": )" + rig::catalog().graph + R"(, "station": )" +
                     rig::catalog().station + "}");
  for (int i = 0; i < 500; ++i) {
    {
      std::lock_guard lock(mutex);
      if (!sent.empty() && sent.back()["type"] == "run.finished") break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  std::lock_guard lock(mutex);
  REQUIRE(sent.back()["type"] == "run.finished");
  std::vector<double> at;
  for (const auto& m : sent)
    if (m["type"] == "scene.patch") at.push_back(m.value("t", -1.0));
  INFO(at.size() << " scene.patch");
  CHECK(at.size() >= 45);  // 2 s at 1/30 s, give or take the 0.04 s between frames
  CHECK(at.size() <= 70);
  CHECK(std::ranges::is_sorted(at));
  CHECK(at.front() >= 0);
  CHECK(at.back() > 1.9);
}

TEST_CASE("a scene.patch is stamped with the end of the step it shows, also on adaptive steps") {
  // The spring's body is at x = cos t: a patch's position matches its own t, never a step ahead.
  for (const auto& settings :
       {json{{"solver", "rk4"}}, json{{"solver", "rk45"}, {"solver_options", {{"rtol", 1e-9}, {"atol", 1e-12}}}}}) {
    const auto run = spring_run(settings);
    int patches = 0;
    for (const auto& m : run.messages) {
      if (m["type"] != "scene.patch") continue;
      ++patches;
      const double t = m["t"];
      for (const auto& e : m["entities"])
        if (e["id"] == "spring-1/body") CHECK_THAT(e["pos"][0].get<double>(), WithinAbs(std::cos(t), 1e-6));
    }
    CHECK(patches > 10);
  }
}

TEST_CASE("a scene.patch sends a field an entity stops sending as its default: a rot back to zero (#126)") {
  Collected out;
  const core::Station spec{.engine = "test", .catalog = &spring_catalog(), .run = {.duration = 1, .real_time = false}};
  REQUIRE(core::run("r", json{{"nodes", json::array()}, {"edges", json::array()}},
                    json{{"objects", {{{"id", "s"}, {"type", "spinner"}}}}}, spec, out.emit(), nullptr, {}) == "done");
  json top;  // the page's: the scene, then every patch over it
  for (const auto& m : out.messages) {
    if (m["type"] == "scene")
      for (const auto& e : m["entities"]) top = e;
    if (m["type"] == "scene.patch")
      for (const auto& e : m["entities"]) top.update(e);
  }
  CHECK(top["rot"] == json::array({0, 0, 0}));  // upright again, not left turned at 0.49
}

TEST_CASE("a scene.patch sends what changed since the scene, field by field: a moving body its pos alone (#126)") {
  const auto run = spring_run({{"solver", "rk4"}});
  const auto scene = std::ranges::find_if(run.messages, [](const json& m) { return m["type"] == "scene"; });
  REQUIRE(scene != run.messages.end());
  json body;  // the page's spring body: the scene's, then every patch over it
  for (const auto& e : (*scene)["entities"])
    if (e["id"] == "spring-1/body") body = e;
  REQUIRE(body.contains("size"));
  int patches = 0;
  double last = 0;
  for (const auto& m : run.messages) {
    if (m["type"] != "scene.patch") continue;
    last = m["t"];
    for (const auto& e : m["entities"]) {
      REQUIRE(e["id"] == "spring-1/body");  // what doesn't move (nothing here) isn't sent
      CHECK(e.size() == 2);  // id and pos: shape, size and colour went once, in the scene
      CHECK(e.contains("pos"));
      body.update(e);
      ++patches;
    }
  }
  CHECK(patches > 10);
  CHECK_THAT(body["pos"][0].get<double>(), WithinAbs(std::cos(last), 1e-6));  // where the last patch put it
  CHECK(body["shape"] == "box");
}
namespace {

// The spring's force from a Gain on x (k = -0.5): x'' = -1.5x, x = cos(√1.5 t). A Gain is
// continuous (#108): evaluated at the solver's minor steps, it closes the loop without a hold.
const json gain_loop_nodes = json::array({{{"id", "gain-1"}, {"type", "gain"}, {"params", {{"k", -0.5}}}}});
const json gain_loop_edges = json::array({{{"from", {"spring-1", "x"}}, {"to", {"gain-1", "u"}}},
                                          {{"from", {"gain-1", "y"}}, {"to", {"spring-1", "force"}}}});
double cos15(double t) { return std::cos(std::sqrt(1.5) * t); }
bool has(const std::string& solver) {
  return std::ranges::find(tk::solve::names(), solver) != tk::solve::names().end();
}

}  // namespace

TEST_CASE("continuous blocks run at the solver's minor steps: a loop through a Gain follows rtol (#108)") {
  // rk4 on the clock: the loop no longer holds the Gain's output for a step.
  const auto rk4 = spring_run({{"solver", "rk4"}}, gain_loop_nodes, gain_loop_edges);
  CHECK(rk4.t.size() == 1001);
  CHECK(worst_error(rk4, cos15) < 1e-7);
  for (const std::string solver : {"rk45", "cvode", "ida"}) {
    if (!has(solver)) continue;
    std::vector<std::pair<double, std::size_t>> runs;  // worst error, samples
    for (const double rtol : {1e-3, 1e-6, 1e-9}) {
      const auto run = spring_run(
          {{"solver", solver}, {"solver_options", {{"rtol", rtol}, {"atol", rtol * 1e-3}, {"max_step", 10}}}},
          gain_loop_nodes, gain_loop_edges);
      INFO(solver << " rtol " << rtol << ": error " << worst_error(run, cos15) << " in " << run.t.size() << " samples");
      CHECK(worst_error(run, cos15) < 300 * rtol);
      CHECK_FALSE(on_the_clock(run));  // the solver's own steps: nothing discrete forces the clock
      runs.emplace_back(worst_error(run, cos15), run.t.size());
    }
    INFO(solver << ": errors " << runs[0].first << ", " << runs[1].first << ", " << runs[2].first);
    CHECK(runs[0].first > 10 * runs[1].first);  // the tolerance decides, and the trace shows it
    CHECK(runs[1].first > 10 * runs[2].first);
    CHECK(runs[0].second < runs[2].second);
  }
}

TEST_CASE("a continuous PID around the plant: rk45's trace follows rtol (#108)") {
  // The rig's continuous PID (its states the run's) on x drives the spring: no exact solution, so
  // a tight run is the reference for x(10). n = 5: a faster derivative filter makes the loop stiff,
  // and rk45's step is then held by stability, not by rtol (a job for cvode).
  const json nodes =
      json::array({{{"id", "pid"}, {"type", "cpid"}, {"params", {{"kp", -2}, {"ki", -1}, {"kd", -0.5}, {"n", 5}}}}});
  const json edges = json::array(
      {{{"from", {"spring-1", "x"}}, {"to", {"pid", "e"}}}, {{"from", {"pid", "u"}}, {"to", {"spring-1", "force"}}}});
  const auto at_end = [&](double rtol) {
    const auto run =
        spring_run({{"solver", "rk45"}, {"solver_options", {{"rtol", rtol}, {"atol", rtol * 1e-3}, {"max_step", 10}}}},
                   nodes, edges);
    REQUIRE(run.t.back() == 10);
    return run;
  };
  const double reference = at_end(1e-12).x.back();
  const auto loose = at_end(1e-3),
             tight = at_end(1e-7);  // measured: 1e-2 → 1.4e-2 off, 1e-4 → 3e-5, 1e-6 → 8e-7, 1e-8 → 9e-9
  INFO("x(10): reference " << reference << ", rtol 1e-3 " << loose.x.back() << ", 1e-7 " << tight.x.back());
  CHECK(loose.x != tight.x);  // not bit-identical: the tolerance reaches the loop
  CHECK(std::abs(loose.x.back() - reference) > 10 * std::abs(tight.x.back() - reference));
  CHECK(std::abs(tight.x.back() - reference) < 1e-6);
  CHECK(loose.t.size() < tight.t.size());
  CHECK(std::ranges::any_of(loose.logs, [](const json& m) {
    return m.value("text", "") == "sample times: continuous, at rk45's steps: spring-1, Continuous PID";
  }));
}

TEST_CASE("discrete blocks fire exactly on their hits beside continuous ones; inherited sample times (#108)") {
  // The Gain loop (continuous), a PD on x (discrete: Δx/dt), a 50 ms Interval (discrete) and an
  // Absolute fed by it (inherited: discrete). The hits force rk45's steps onto the clock.
  json nodes = gain_loop_nodes, edges = gain_loop_edges;
  for (const auto& n : json::array({{{"id", "pd"}, {"type", "pd"}, {"params", {{"kp", 0}, {"kd", 1}}}},
                                    {{"id", "dx"}, {"type", "graph"}},
                                    {{"id", "tick"}, {"type", "interval"}, {"params", {{"interval", 50}}}},
                                    {{"id", "abs-1"}, {"type", "absolute"}},
                                    {{"id", "ticks"}, {"type", "graph"}}}))
    nodes.push_back(n);
  for (const auto& e : json::array({{{"from", {"spring-1", "x"}}, {"to", {"pd", "e"}}},
                                    {{"from", {"pd", "u"}}, {"to", {"dx", "in"}}},
                                    {{"from", {"tick", "y"}}, {"to", {"abs-1", "u"}}},
                                    {{"from", {"abs-1", "y"}}, {"to", {"ticks", "in"}}}}))
    edges.push_back(e);
  for (const std::string solver : {"rk45", "cvode", "ida"}) {
    if (!has(solver)) continue;
    const auto run =
        spring_run({{"solver", solver}, {"solver_options", {{"rtol", 1e-8}, {"atol", 1e-11}}}}, nodes, edges);
    INFO(solver);
    CHECK(run.t.size() == 1001);
    CHECK(on_the_clock(run));
    CHECK(worst_error(run, cos15) < 1e-6);  // the continuous loop is as exact as rtol, on the clock too
    double worst = 0;
    int pulses = 0;
    for (const auto& m : run.messages) {
      if (m["type"] != "signal") continue;
      const double t = m["t"];
      const double w = std::sqrt(1.5);
      if (m["node"] == "dx" && t > 0.05)
        worst = std::max(worst, std::abs(m["v"].get<double>() + w * std::sin(w * (t - 0.005))));
      if (m["node"] == "ticks" && m["v"].get<double>() > 0.5) ++pulses;
    }
    CHECK(worst < 1e-4);  // PD's dt is the step since its last hit
    CHECK(pulses >= 195);
    CHECK(pulses <= 202);
    CHECK(std::ranges::any_of(run.logs, [&](const json& m) {
      return m.value("text", "") == "sample times: continuous, at " + solver +
                                        "'s steps: spring-1, Gain; discrete, every 0.01 s (" + solver +
                                        "'s steps stop at each): Interval, PD, Absolute";
    }));
  }
}

TEST_CASE("an algebraic loop through continuous blocks fails the run, naming it (#108)") {
  // x into a Sum whose other input is a Gain on the Sum: s = x + 0.5·s, continuous, no state between
  json nodes = gain_loop_nodes, edges = gain_loop_edges;
  nodes.push_back({{"id", "s1"}, {"type", "sum"}});
  nodes.push_back({{"id", "g1"}, {"type", "gain"}, {"params", {{"k", 0.5}}}});
  edges.push_back({{"from", {"spring-1", "x"}}, {"to", {"s1", "a"}}});
  edges.push_back({{"from", {"g1", "y"}}, {"to", {"s1", "b"}}});
  edges.push_back({{"from", {"s1", "y"}}, {"to", {"g1", "u"}}});
  Collected out;
  const json station = {{"objects", {{{"id", "spring-1"}, {"type", "spring"}, {"props", {{"k", 1}, {"x0", 1}}}}}}};
  json graph = {{"nodes", {{{"id", "spring-1"}, {"type", "spring"}}}}, {"edges", edges}};
  for (const auto& n : nodes) graph["nodes"].push_back(n);
  const core::Station spec{.engine = "test", .catalog = &spring_catalog(), .run = {.duration = 1, .real_time = false}};
  CHECK(core::run("r", graph, station, spec, out.emit(), nullptr, {}) == "failed");
  CHECK(std::ranges::any_of(out.messages, [](const json& m) {
    return m["type"] == "log" && m["level"] == "error" &&
           m.value("text", "").find("an algebraic loop through continuous blocks (") != std::string::npos;
  }));
}

TEST_CASE("cvode and ida finish runs whose free steps go past the next end (#109 review)") {
  // CV_ONE_STEP may take a longer step than it proposed: the state at the end is interpolated, never a
  // stop time behind the solver's own t ("tstop is behind current t").
  const json pid =
      json::array({{{"id", "pid"}, {"type", "cpid"}, {"params", {{"kp", -2}, {"ki", -0.5}, {"kd", -0.5}, {"n", 10}}}}});
  const json pid_edges = json::array(
      {{{"from", {"spring-1", "x"}}, {"to", {"pid", "e"}}}, {{"from", {"pid", "u"}}, {"to", {"spring-1", "force"}}}});
  for (const std::string solver : {"cvode", "ida"}) {
    if (!has(solver)) continue;
    for (const double rtol : {1e-2, 1e-3, 1e-4}) {
      INFO(solver << " rtol " << rtol);
      const auto open = spring_run({{"solver", solver}, {"solver_options", {{"rtol", rtol}}}});  // spring + graph, 10 s
      CHECK(open.t.back() == 10);
      CHECK(worst_error(open) < 300 * rtol);
      const auto closed = spring_run({{"solver", solver}, {"solver_options", {{"rtol", rtol}}}}, pid, pid_edges);
      CHECK(closed.t.back() == 10);
    }
  }
}

TEST_CASE("an algebraic loop runs at the hits unless a continuous state reaches its pure blocks (#109 review)") {
  const auto ran = [](const json& nodes, const json& edges) {
    Collected out;
    const json station = {{"objects", {{{"id", "spring-1"}, {"type", "spring"}, {"props", {{"k", 1}, {"x0", 1}}}}}}};
    json graph = {{"nodes", {{{"id", "spring-1"}, {"type", "spring"}}}}, {"edges", edges}};
    for (const auto& n : nodes) graph["nodes"].push_back(n);
    const core::Station spec{
        .engine = "test", .catalog = &spring_catalog(), .run = {.duration = 1, .real_time = false}};
    const bool done = core::run("r", graph, station, spec, out.emit(), nullptr, {}, {{"solver", "rk45"}}) == "done";
    for (const auto& m : out.messages)
      if (m["type"] == "log" && m["level"] == "error") UNSCOPED_INFO(m.value("text", ""));
    return done;
  };
  const json sum_gain =
      json::array({{{"id", "s1"}, {"type", "sum"}}, {{"id", "g1"}, {"type", "gain"}, {"params", {{"k", 0.5}}}}});
  // a Step into Sum ↔ Gain, the Model untouched: solved at the hits, as before
  json nodes = sum_gain;
  nodes.push_back({{"id", "step-1"}, {"type", "step"}});
  CHECK(ran(nodes, json::array({{{"from", {"step-1", "y"}}, {"to", {"s1", "a"}}},
                                {{"from", {"g1", "y"}}, {"to", {"s1", "b"}}},
                                {{"from", {"s1", "y"}}, {"to", {"g1", "u"}}}})));
  // x into Sum ↔ a discrete PID: the loop has state, solved at the hits
  CHECK(ran(
      json::array({{{"id", "s1"}, {"type", "sum"}}, {{"id", "pd"}, {"type", "test_pid"}, {"params", {{"kp", 0.5}}}}}),
      json::array({{{"from", {"spring-1", "x"}}, {"to", {"s1", "a"}}},
                   {{"from", {"pd", "u"}}, {"to", {"s1", "b"}}},
                   {{"from", {"s1", "y"}}, {"to", {"pd", "e"}}}})));
}

TEST_CASE("cvode around a discrete PID starts afresh at each hit its output changes (#109 review)") {
  // The rig's PID (discrete: Δe/dt, Σe·dt) on x drives the spring: its output jumps at every hit, and
  // BDF history from before a jump is no history for after it.
  const json nodes =
      json::array({{{"id", "pid"}, {"type", "test_pid"}, {"params", {{"kp", -2}, {"ki", -0.5}, {"kd", -0.5}}}}});
  const json edges = json::array(
      {{{"from", {"spring-1", "x"}}, {"to", {"pid", "e"}}}, {{"from", {"pid", "u"}}, {"to", {"spring-1", "force"}}}});
  const double reference =
      spring_run({{"solver", "rk45"}, {"solver_options", {{"rtol", 1e-12}, {"atol", 1e-15}}}}, nodes, edges).x.back();
  for (const std::string solver : {"cvode", "ida"}) {
    if (!has(solver)) continue;
    for (const double rtol : {1e-6, 1e-9}) {
      const auto run =
          spring_run({{"solver", solver}, {"solver_options", {{"rtol", rtol}, {"atol", rtol * 1e-3}}}}, nodes, edges);
      INFO(solver << " rtol " << rtol << ": x(10) " << run.x.back() << ", reference " << reference);
      REQUIRE(run.t.back() == 10);
      CHECK(std::abs(run.x.back() - reference) < 1e4 * rtol);
    }
  }
}

TEST_CASE(
    "the minor steps evaluate only what a continuous state reads: a long chain to a Scope costs no more (#109 review)") {
  // 1500 Gains from x to a graph, nothing fed back: evaluated at the major steps only, as fast as the
  // same chain fed by a discrete block (on the clock).
  const auto chain = [](const std::string& from) {
    json nodes = json::array(), edges = json::array();
    std::string last = from, port = from == "spring-1" ? "x" : "u";
    for (int i = 0; i < 1500; ++i) {
      const std::string id = "c" + std::to_string(i);
      nodes.push_back({{"id", id}, {"type", "gain"}, {"params", {{"k", 1.0}}}});
      edges.push_back({{"from", {last, port}}, {"to", {id, "u"}}});
      last = id, port = "y";
    }
    nodes.push_back({{"id", "end"}, {"type", "graph"}});
    edges.push_back({{"from", {last, "y"}}, {"to", {"end", "in"}}});
    return std::pair{nodes, edges};
  };
  const auto timed = [](const json& nodes, const json& edges) {
    const auto start = std::chrono::steady_clock::now();
    spring_run({{"solver", "rk4"}, {"duration", 2}}, nodes, edges);
    return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
  };
  auto [continuous_nodes, continuous_edges] = chain("spring-1");
  auto [clock_nodes, clock_edges] = chain("pd");
  clock_nodes.push_back({{"id", "pd"}, {"type", "pd"}, {"params", {{"kp", 1}, {"kd", 0}}}});
  clock_edges.push_back({{"from", {"spring-1", "x"}}, {"to", {"pd", "e"}}});
  const double on_clock = timed(clock_nodes, clock_edges), continuous = timed(continuous_nodes, continuous_edges);
  INFO("clock " << on_clock << " s, continuous " << continuous << " s");
  CHECK(continuous < 2 * on_clock);
}

namespace {

// A graph on no station objects, its graph monitors' samples by node (#126).
struct Samples {
  std::map<std::string, std::vector<std::pair<double, double>>> by_node;
  std::vector<json> messages;
  json times;  // run.sample_times' nodes
  bool logged(const std::string& text) const {
    return std::ranges::any_of(messages,
                               [&](const json& m) { return m["type"] == "log" && m.value("text", "") == text; });
  }
};
const tk::Catalog& sample_catalog() {
  static const tk::Catalog catalog = tk::load_descriptor(
      "domain = \"rig\"\nimport = [\"base\", \"board\", \"control\", \"math\", \"signal\", \"step\"]\n",
      rig::registry());
  return catalog;
}
Samples sample_run(const json& graph, const json& settings, double duration = 10) {
  Collected out;
  const core::Station spec{
      .engine = "test", .catalog = &sample_catalog(), .run = {.duration = duration, .real_time = false}};
  const auto status = core::run("r", graph, json{{"objects", json::array()}}, spec, out.emit(), nullptr, {}, settings);
  std::string errors;  // why, when it failed
  for (const auto& m : out.messages)
    if (m["type"] == "log" && m.value("level", "") == "error") errors += m.value("text", "") + "\n";
  INFO(errors);
  REQUIRE(status == "done");
  Samples s;
  s.messages = out.messages;
  for (const auto& m : out.messages) {
    if (m["type"] == "signal" && m["v"].is_number()) s.by_node[m["node"]].emplace_back(m["t"], m["v"]);
    if (m["type"] == "run.sample_times") s.times = m["nodes"];
  }
  return s;
}
const json sine_to_graph = {
    {"nodes", {{{"id", "sine"}, {"type", "sine"}, {"params", {{"frequency", 0.5}}}}, {{"id", "g"}, {"type", "graph"}}}},
    {"edges", {{{"from", {"sine", "y"}}, {"to", {"g", "in"}}}}}};

}  // namespace

TEST_CASE("a Sine on its own is continuous: it follows the solver's steps and max step (#126)") {
  const auto exact = [](double t) { return std::sin(std::numbers::pi * t); };
  const auto check_exact = [&](const Samples& s) {
    for (const auto& [t, v] : s.by_node.at("g"))
      REQUIRE(std::abs(v - exact(t)) < 1e-12);  // evaluated at each major step, exactly
  };
  // A fixed-step solver: the clock step, as it always was.
  const auto rk4 = sample_run(sine_to_graph, {{"solver", "rk4"}});
  CHECK(rk4.by_node.at("g").size() == 1001);
  check_exact(rk4);
  // rk45 with no state to control: its largest step, a fiftieth of the run (0.2 s) by default, as Simulink's.
  const auto coarse = sample_run(sine_to_graph, {{"solver", "rk45"}});
  CHECK(coarse.by_node.at("g").size() == 51);
  CHECK(std::abs(coarse.by_node.at("g")[1].first - 0.2) < 1e-9);
  check_exact(coarse);
  // max step decides how finely the sine is drawn
  const auto fine = sample_run(sine_to_graph, {{"solver", "rk45"}, {"solver_options", {{"max_step", 0.05}}}});
  CHECK(fine.by_node.at("g").size() == 201);
  CHECK(std::abs(fine.by_node.at("g").back().first - 10) < 1e-9);
  check_exact(fine);
  // It follows the solver: no "changes nothing" note, Run settings hears "solver", the Console and run.sample_times say why.
  CHECK(std::ranges::none_of(coarse.messages, [](const json& m) {
    return m.value("text", "").find("the solver settings change nothing") != std::string::npos;
  }));
  const auto done = std::ranges::find_if(coarse.messages, [](const json& m) { return m["type"] == "run.finished"; });
  REQUIRE(done != coarse.messages.end());
  CHECK(done->value("integrated", "") == "solver");
  CHECK(coarse.logged("sample times: continuous, at rk45's steps: Sine"));
  CHECK(coarse.times == json{{"sine", {{"kind", "continuous"}}}});
}

TEST_CASE("sample times propagate: inherited from the inputs, constants, discrete hits (#126)") {
  // Number → Gain: constant. Sine + Number → Sum: continuous. Interval → Absolute: discrete, at the clock.
  const json graph = {{"nodes",
                       {{{"id", "k"}, {"type", "constant"}, {"params", {{"value", 2}}}},
                        {{"id", "gain"}, {"type", "gain"}, {"params", {{"k", 3}}}},
                        {{"id", "sine"}, {"type", "sine"}},
                        {{"id", "sum"}, {"type", "sum"}},
                        {{"id", "tick"}, {"type", "interval"}, {"params", {{"interval", 50}}}},
                        {{"id", "abs-1"}, {"type", "absolute"}},
                        {{"id", "g"}, {"type", "graph"}},
                        {{"id", "h"}, {"type", "graph"}}}},
                      {"edges",
                       {{{"from", {"k", "y"}}, {"to", {"gain", "u"}}},
                        {{"from", {"sine", "y"}}, {"to", {"sum", "a"}}},
                        {{"from", {"gain", "y"}}, {"to", {"sum", "b"}}},
                        {{"from", {"sum", "y"}}, {"to", {"g", "in"}}},
                        {{"from", {"tick", "y"}}, {"to", {"abs-1", "u"}}},
                        {{"from", {"abs-1", "y"}}, {"to", {"h", "in"}}}}}};
  const auto run = sample_run(graph, {{"solver", "rk45"}});
  CHECK(run.times == json{{"k", {{"kind", "constant"}}},
                          {"gain", {{"kind", "constant"}}},
                          {"sine", {{"kind", "continuous"}}},
                          {"sum", {{"kind", "continuous"}}},
                          {"tick", {{"kind", "discrete"}, {"period", 0.01}}},
                          {"abs-1", {{"kind", "discrete"}, {"period", 0.01}}}});
  // the Interval's hits are forced major steps: rk45 keeps the clock, every hit exact
  const auto& g = run.by_node.at("g");
  CHECK(g.size() == 1001);
  for (std::size_t i = 0; i < g.size(); ++i) {
    REQUIRE(std::abs(g[i].first - static_cast<double>(i) * 0.01) < 1e-9);
    REQUIRE(std::abs(g[i].second - (std::sin(2 * std::numbers::pi * g[i].first) + 6)) < 1e-9);
  }
  CHECK(run.logged(
      "sample times: continuous, at rk45's steps: Sine, Sum; discrete, every 0.01 s (rk45's steps stop at each): Interval, Absolute; constant: Number, Gain"));
  // No continuous state, and the Interval's hits hold every step to the clock: no solver setting changes
  // anything (rk45 and Euler draw the same), so the run says so, as before (#116; #142 review).
  const auto finished = std::ranges::find_if(run.messages, [](const json& m) { return m["type"] == "run.finished"; });
  REQUIRE(finished != run.messages.end());
  CHECK(finished->value("integrated", "") == "none");
  CHECK(std::ranges::any_of(run.messages, [](const json& m) {
    return m.value("text", "").find("the solver settings change nothing here") != std::string::npos;
  }));
  CHECK(sample_run(graph, {{"solver", "euler"}}).by_node.at("g") == g);
  // nothing continuous: as before, every block on the clock and the solver settings change nothing
  const json discrete_only = {{"nodes", {{{"id", "k"}, {"type", "constant"}}, {{"id", "g"}, {"type", "graph"}}}},
                              {"edges", {{{"from", {"k", "y"}}, {"to", {"g", "in"}}}}}};
  const auto still = sample_run(discrete_only, {{"solver", "rk45"}});
  CHECK(still.by_node.at("g").size() == 1001);
  const auto done = std::ranges::find_if(still.messages, [](const json& m) { return m["type"] == "run.finished"; });
  REQUIRE(done != still.messages.end());
  CHECK(done->value("integrated", "") == "none");
}

TEST_CASE(
    "a generator with its t wired, or an f(t) of other inputs, inherits its sample time, as Simulink's Fcn (#126)") {
  const json graph = {{"nodes",
                       {{{"id", "tick"}, {"type", "interval"}, {"params", {{"interval", 50}}}},
                        {{"id", "shaped"}, {"type", "ease"}},  // t wired: a function of the Interval
                        {{"id", "k"}, {"type", "constant"}},
                        {{"id", "twice"}, {"type", "function"}, {"params", {{"f", "2 * u"}}}},  // of a Number only
                        {{"id", "wave"}, {"type", "function"}, {"params", {{"f", "sin(t)"}}}},  // of the clock
                        {{"id", "g"}, {"type", "graph"}}}},
                      {"edges",
                       {{{"from", {"tick", "y"}}, {"to", {"shaped", "t"}}},
                        {{"from", {"k", "y"}}, {"to", {"twice", "u"}}},
                        {{"from", {"wave", "y"}}, {"to", {"g", "in"}}}}}};
  const auto run = sample_run(graph, {{"solver", "rk4"}}, 1);
  CHECK(run.times["shaped"] == json{{"kind", "discrete"}, {"period", 0.01}});
  CHECK(run.times["twice"] == json{{"kind", "constant"}});
  CHECK(run.times["wave"] == json{{"kind", "continuous"}});
}

TEST_CASE("a Step flow's signal blocks get sample times too, at the Step flow's clock (#126)") {
  const json graph = {{"nodes",
                       {{{"id", "start"}, {"type", "start"}},
                        {{"id", "wait"}, {"type", "wait"}, {"params", {{"seconds", 0.5}}}},
                        {{"id", "stop"}, {"type", "stop"}},
                        {{"id", "sine"}, {"type", "sine"}},
                        {{"id", "k"}, {"type", "constant"}},
                        {{"id", "g"}, {"type", "graph"}}}},
                      {"edges",
                       {{{"from", {"start", "next"}}, {"to", {"wait", "in"}}},
                        {{"from", {"wait", "next"}}, {"to", {"stop", "in"}}},
                        {{"from", {"sine", "y"}}, {"to", {"g", "in"}}}}}};
  const auto run = sample_run(graph, {{"solver", "rk45"}});
  CHECK(run.times == json{{"sine", {{"kind", "continuous"}}}, {"k", {{"kind", "constant"}}}});
  CHECK(run.logged("sample times, at the Step flow's clock (every 0.01 s): continuous: Sine; constant: Number"));
  for (const auto& [t, v] : run.by_node.at("g"))
    REQUIRE(std::abs(t * 100 - std::round(t * 100)) < 1e-6);  // on the clock
}

// Not run by default (`paperboat_tests "[bench]"`): the engine's own cost per block per step, for #126's
// performance work. 20 chains of a Sine through 15 Gains to a Graph (340 blocks), 20,000 clock steps.
TEST_CASE("bench: 340 blocks for 20,000 clock steps", "[.][bench]") {
  json nodes = json::array(), edges = json::array();
  for (int c = 0; c < 20; ++c) {
    const std::string s = "s" + std::to_string(c);
    nodes.push_back({{"id", s}, {"type", "sine"}});
    std::string last = s;
    for (int i = 0; i < 15; ++i) {
      const std::string g = "g" + std::to_string(c) + "_" + std::to_string(i);
      nodes.push_back({{"id", g}, {"type", "gain"}});
      edges.push_back({{"from", {last, "y"}}, {"to", {g, "u"}}});
      last = g;
    }
    nodes.push_back({{"id", "o" + std::to_string(c)}, {"type", "graph"}});
    edges.push_back({{"from", {last, "y"}}, {"to", {"o" + std::to_string(c), "in"}}});
  }
  std::size_t messages = 0;
  const core::Station spec{
      .engine = "test", .catalog = &sample_catalog(), .run = {.dt = 0.001, .duration = 20, .real_time = false}};
  const auto start = std::chrono::steady_clock::now();
  REQUIRE(core::run("r", json{{"nodes", nodes}, {"edges", edges}}, json{{"objects", json::array()}}, spec,
                    [&](const json&) { ++messages; }, nullptr, {}) == "done");
  const double s = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
  WARN("340 blocks × 20,000 steps in " << s << " s: " << s / 340 / 20000 * 1e9 << " ns per block per step; " << messages
                                       << " messages");
}

// ---- Built-in continuous blocks (#126 b) ----

namespace {

// `nodes` → a graph `g` on `port` of `from`, on the scratchpad-like catalog, with these run settings.
Samples continuous_run(json nodes, json edges, const std::string& from, const json& settings, double duration = 4) {
  nodes.push_back({{"id", "g"}, {"type", "graph"}});
  edges.push_back({{"from", {from, "y"}}, {"to", {"g", "in"}}});
  return sample_run({{"nodes", nodes}, {"edges", edges}}, settings, duration);
}
double worst(const Samples& s, const std::function<double(double)>& exact, const std::string& node = "g") {
  double w = 0;
  for (const auto& [t, v] : s.by_node.at(node)) w = std::max(w, std::abs(v - exact(t)));
  return w;
}
json rk45(double rtol) { return {{"solver", "rk45"}, {"solver_options", {{"rtol", rtol}, {"atol", rtol * 1e-3}}}}; }

}  // namespace

TEST_CASE(
    "the owner's tone.psf (a Sine into the control toolkit's Integrator) runs on the built-in one: 1 − cos, within rtol (#126)") {
  // Saved against simplicial-toolkit-control 0.2.0's integrator: the same type and params, now built in.
  std::ifstream file(std::string(PAPERBOAT_TEST_DATA) + "/tone.psf");
  const json psf = json::parse(file);
  const double gain = 2, freq = 0.5, w = 2 * std::numbers::pi * freq;
  const auto exact = [&](double t) { return gain * (1 - std::cos(w * t)) / w; };  // ∫ gain·sin(wt)
  // f(t) alone into an Integrator: rk45 is exact well within rtol at its largest step
  for (const double rtol : {1e-3, 1e-6, 1e-9}) {
    Collected out;
    const core::Station spec{
        .engine = "test", .catalog = &sample_catalog(), .run = {.duration = 1, .real_time = false}};
    json settings = psf["run"];
    settings["solver_options"] = {{"rtol", rtol}, {"atol", rtol * 1e-3}};
    REQUIRE(core::run("r", psf["flow"], json{{"objects", json::array()}}, spec, out.emit(), nullptr, {}, settings,
                      psf["variables"]) == "done");
    double err = 0;
    int n = 0;
    for (const auto& m : out.messages) {
      if (m["type"] != "signal" || m["node"] != "graph-out") continue;
      err = std::max(err, std::abs(m["v"].get<double>() - exact(m["t"])));
      ++n;
    }
    INFO("rtol " << rtol << ": error " << err << " in " << n << " samples");
    CHECK(n > 10);
    CHECK(err < 100 * rtol);
  }
}

TEST_CASE("Integrator: limits hold it, a rising reset puts it back to its initial value (#126)") {
  // sin(πt) into an Integrator limited to [-1, 0.5]: (1 − cos πt)/π until it reaches 0.5, held there
  // while u > 0 (to t = 1), then down from 0.5: at t = 2, 0.5 − 2/π.
  const json limited =
      json::array({{{"id", "sine"}, {"type", "sine"}, {"params", {{"frequency", 0.5}}}},
                   {{"id", "int"}, {"type", "integrator"}, {"params", {{"limit", 1}, {"lower", -1}, {"upper", 0.5}}}}});
  const json wire = json::array({{{"from", {"sine", "y"}}, {"to", {"int", "u"}}}});
  for (const auto& settings : {json{{"solver", "rk4"}}, rk45(1e-8)}) {
    const auto run = continuous_run(limited, wire, "int", settings, 2);
    INFO(settings.dump());
    double top = -1, at2 = 0;
    for (const auto& [t, v] : run.by_node.at("g")) {
      top = std::max(top, v);
      if (std::abs(t - 2) < 1e-9) at2 = v;
      if (t > 0.75 && t < 1) CHECK_THAT(v, WithinAbs(0.5, 1e-9));  // held at the limit
    }
    CHECK_THAT(top, WithinAbs(0.5, 1e-12));
    CHECK_THAT(at2, WithinAbs(0.5 - 2 / std::numbers::pi, 2e-3));  // the limit's corner costs a step of accuracy
  }
  // A Number 1 into an Integrator reset by a Step at 1 s: y = t, then t − 1.
  const json reset = json::array({{{"id", "one"}, {"type", "constant"}},
                                  {{"id", "at"}, {"type", "step"}, {"params", {{"at", 1}}}},
                                  {{"id", "int"}, {"type", "integrator"}}});
  const json wires =
      json::array({{{"from", {"one", "y"}}, {"to", {"int", "u"}}}, {{"from", {"at", "y"}}, {"to", {"int", "reset"}}}});
  const auto run = continuous_run(reset, wires, "int", {{"solver", "rk4"}}, 2);
  // reset at the 1 s hit: its output (no feedthrough) shows it from the next sample
  CHECK(worst(run, [](double t) { return t < 1 + 1e-9 ? t : t - 1; }) < 1e-9);
}

TEST_CASE(
    "Transfer function, zero-pole-gain, state space and derivative: their step and ramp responses, within rtol (#126)") {
  const auto through = [](const json& block) {
    return continuous_run(json::array({{{"id", "one"}, {"type", "step"}, {"params", {{"at", 0}}}}, block}),
                          json::array({{{"from", {"one", "y"}}, {"to", {block["id"], "u"}}}}), block["id"], rk45(1e-9),
                          4);
  };
  const auto lag = [](double t) { return 1 - std::exp(-t); };  // 1/(s + 1)
  CHECK(worst(through({{"id", "tf"}, {"type", "transfer_fn"}, {"params", {{"num", "1"}, {"den", "1 1"}}}}), lag) <
        1e-6);
  CHECK(worst(through({{"id", "zp"}, {"type", "zpk"}, {"params", {{"poles", "-1"}, {"gain", 1}}}}), lag) < 1e-6);
  // state space takes and gives vectors: a Mux in, a Demux out
  const json ss = {
      {"nodes",
       {{{"id", "one"}, {"type", "step"}, {"params", {{"at", 0}}}},
        {{"id", "in"}, {"type", "mux"}, {"params", {{"names", "a"}}}},
        {{"id", "ss"}, {"type", "state_space"}, {"params", {{"A", "-1"}, {"B", "1"}, {"C", "1"}, {"D", "0"}}}},
        {{"id", "out"}, {"type", "demux"}, {"params", {{"names", "a"}}}},
        {{"id", "g"}, {"type", "graph"}}}},
      {"edges",
       {{{"from", {"one", "y"}}, {"to", {"in", "a"}}},
        {{"from", {"in", "y"}}, {"to", {"ss", "u"}}},
        {{"from", {"ss", "y"}}, {"to", {"out", "u"}}},
        {{"from", {"out", "a"}}, {"to", {"g", "in"}}}}}};
  CHECK(worst(sample_run(ss, rk45(1e-9), 4), lag) < 1e-6);
  // a Ramp's derivative through s/(τs + 1): 1 − e^(−t/τ) (realized on the solver; Tustin, its default, is discrete)
  const auto ramp = continuous_run(
      json::array({{{"id", "r"}, {"type", "ramp"}},
                   {{"id", "d"}, {"type", "derivative"}, {"params", {{"tau", 0.1}, {"realize", "solver"}}}}}),
      json::array({{{"from", {"r", "y"}}, {"to", {"d", "u"}}}}), "d", rk45(1e-9), 2);
  CHECK(worst(ramp, [](double t) { return 1 - std::exp(-t / 0.1); }) < 1e-5);
}

TEST_CASE("Transport delay: the input delay seconds ago, its initial value until then; the hits exact (#126)") {
  const auto run =
      continuous_run(json::array({{{"id", "sine"}, {"type", "sine"}},
                                  {{"id", "late"}, {"type", "transport_delay"}, {"params", {{"delay", 0.25}}}}}),
                     json::array({{{"from", {"sine", "y"}}, {"to", {"late", "u"}}}}), "late", {{"solver", "rk4"}}, 2);
  CHECK(run.by_node.at("g").size() == 201);
  CHECK(worst(run, [](double t) { return t < 0.25 - 1e-9 ? 0.0 : std::sin(2 * std::numbers::pi * (t - 0.25)); }) <
        1e-9);
  CHECK(run.times["late"]["kind"] == "discrete");  // it takes its input at the hits
}

TEST_CASE("an Integrator inside a story integrates while the story runs, for its seconds, and holds after (#126)") {
  const json graph = {
      {"nodes",
       {{{"id", "start"}, {"type", "start"}},
        {{"id", "one"}, {"type", "constant"}},
        {{"id", "int"}, {"type", "integrator"}},
        {{"id", "wait"}, {"type", "wait"}, {"params", {{"seconds", 0.5}}}},
        {{"id", "stop"}, {"type", "stop"}},
        {{"id", "g"}, {"type", "graph"}}}},
      {"edges",
       {{{"from", {"start", "next"}}, {"to", {"ramp-up", "in"}}},
        {{"from", {"ramp-up", "next"}}, {"to", {"wait", "in"}}},
        {{"from", {"wait", "next"}}, {"to", {"stop", "in"}}},
        {{"from", {"one", "y"}}, {"to", {"int", "u"}}},
        {{"from", {"int", "y"}}, {"to", {"g", "in"}}}}},
      {"groups", {{{"id", "ramp-up"}, {"kind", "story"}, {"nodes", {"one", "int"}}, {"params", {{"seconds", 1.5}}}}}}};
  const auto run = sample_run(graph, {{"solver", "rk45"}}, 10);
  const auto& g = run.by_node.at("g");
  REQUIRE_FALSE(g.empty());
  // From Start (t = 0), 1 for its 1.5 s, integrated by the run's solver: y = t at each pass, and the Graph
  // outside reads it from the story's last pass (t − 0.01); its last pass is at 1.49 s, and it leaves exactly at
  // 1.5 s; that output holds while the Wait runs.
  CHECK_THAT(g.back().second, WithinAbs(1.49, 1e-9));
  for (const auto& [t, v] : g)
    if (t > 0.005 && t < 1.5 - 1e-9) REQUIRE_THAT(v, WithinAbs(t - 0.01, 1e-9));
  CHECK(g.back().first > 1.9);  // sampled through the Wait too
}

TEST_CASE("a Step flow's steps end at a Pulse's edges too, so what integrates it is exact (#158 review)") {
  // Pulse (1 for 37 % of each 1 s, from 0.2033 s, edges off the clock) → Integrator beside a 3 s Wait: 3 × 0.37
  const json graph = {{"nodes",
                       {{{"id", "start"}, {"type", "start"}},
                        {{"id", "wait"}, {"type", "wait"}, {"params", {{"seconds", 3}}}},
                        {{"id", "stop"}, {"type", "stop"}},
                        {{"id", "p"}, {"type", "pulse"}, {"params", {{"period", 1}, {"width", 37}, {"delay", 0.2033}}}},
                        {{"id", "int"}, {"type", "integrator"}},
                        {{"id", "g"}, {"type", "graph"}}}},
                      {"edges",
                       {{{"from", {"start", "next"}}, {"to", {"wait", "in"}}},
                        {{"from", {"wait", "next"}}, {"to", {"stop", "in"}}},
                        {{"from", {"p", "y"}}, {"to", {"int", "u"}}},
                        {{"from", {"int", "y"}}, {"to", {"g", "in"}}}}}};
  for (const char* solver : {"rk4", "rk45"}) {
    INFO(solver);
    const auto run = sample_run(graph, {{"solver", solver}}, 10);
    const auto& g = run.by_node.at("g");
    for (const double edge : {0.2033, 0.5733, 1.2033, 1.5733, 2.2033, 2.5733})
      CHECK(std::ranges::any_of(g, [&](const auto& s) { return std::abs(s.first - edge) < 1e-9; }));
    REQUIRE(g.back().first > 2.6);
    CHECK_THAT(g.back().second, WithinAbs(3 * 0.37, 1e-6));
  }
}

TEST_CASE(
    "Refine: a Scope logs refine − 1 more points inside each major step, the continuous signals evaluated there (#126 c)") {
  const auto exact = [](double t) { return std::sin(std::numbers::pi * t); };
  // rk45 with no state steps every 0.2 s; refine 4 draws the Sine at every 0.05 s, exactly
  const auto refined = sample_run(sine_to_graph, {{"solver", "rk45"}, {"refine", 4}});
  const auto& g = refined.by_node.at("g");
  CHECK(g.size() == 201);
  for (std::size_t i = 0; i < g.size(); ++i) {
    REQUIRE(std::abs(g[i].first - 0.05 * static_cast<double>(i)) < 1e-9);
    REQUIRE(std::abs(g[i].second - exact(g[i].first)) < 1e-12);
  }
  // The spring Model (x = cos t): inside a step its state is interpolated (cubic Hermite), within that error at a
  // 0.2 s step; the major steps' samples are the same as without refine (logging changes nothing the run computes).
  const json loose = {{"solver", "rk45"}, {"solver_options", {{"rtol", 1e-8}, {"atol", 1e-11}, {"max_step", 0.2}}}};
  json fine_settings = loose;
  fine_settings["refine"] = 4;
  const auto plain = spring_run(loose), fine = spring_run(fine_settings);
  CHECK(fine.t.size() > 3 * plain.t.size());
  double worst_inside = 0;
  std::size_t matched = 0;
  for (std::size_t i = 0; i < fine.t.size(); ++i) {
    worst_inside = std::max(worst_inside, std::abs(fine.x[i] - std::cos(fine.t[i])));
    for (std::size_t k = 0; k < plain.t.size(); ++k)
      if (plain.t[k] == fine.t[i]) {
        REQUIRE(plain.x[k] == fine.x[i]);
        ++matched;
      }
  }
  CHECK(matched == plain.t.size());
  CHECK(worst_inside < 1e-4);  // cubic Hermite: h^4 / 384 the fourth derivative at h = 0.2
}

TEST_CASE(
    "Output step: a Scope logs at its multiples only, inside the steps too; a discrete flow is decimated (#126 c)") {
  const auto exact = [](double t) { return std::sin(std::numbers::pi * t); };
  for (const auto& settings : {json{{"solver", "rk45"}, {"output_step", 0.05}},  // steps of 0.2 s
                               json{{"solver", "rk45"},
                                    {"output_step", 0.3},
                                    {"solver_options", {{"max_step", 0.07}}}},  // steps across the grid
                               json{{"solver", "rk4"}, {"output_step", 0.05}}}) {  // every 0.01 s
    INFO(settings.dump());
    const double step = settings["output_step"];
    const auto run = sample_run(sine_to_graph, settings);
    const auto& g = run.by_node.at("g");
    CHECK(g.size() == static_cast<std::size_t>(std::lround(10 / step)) + 1);
    for (std::size_t i = 0; i < g.size(); ++i) {
      REQUIRE(std::abs(g[i].first - step * static_cast<double>(i)) < 1e-9);
      REQUIRE(std::abs(g[i].second - exact(g[i].first)) < 1e-12);
    }
  }
  // An Interval (discrete) into a Graph, every 0.1 s instead of every clock step
  const json ticks = {
      {"nodes",
       {{{"id", "tick"}, {"type", "interval"}, {"params", {{"interval", 200}}}}, {{"id", "g"}, {"type", "graph"}}}},
      {"edges", {{{"from", {"tick", "y"}}, {"to", {"g", "in"}}}}}};
  CHECK(sample_run(ticks, {{"output_step", 0.1}}).by_node.at("g").size() == 101);
  // what isn't a setting is refused
  Collected out;
  const core::Station spec{.engine = "test", .catalog = &sample_catalog(), .run = {.duration = 1, .real_time = false}};
  CHECK(core::run("r", sine_to_graph, json{{"objects", json::array()}}, spec, out.emit(), nullptr, {},
                  {{"refine", 0}}) == "failed");
  CHECK(core::run("r", sine_to_graph, json{{"objects", json::array()}}, spec, out.emit(), nullptr, {},
                  {{"refine", 2.5}}) == "failed");
  CHECK(core::run("r", sine_to_graph, json{{"objects", json::array()}}, spec, out.emit(), nullptr, {},
                  {{"output_step", -1}}) == "failed");
}

TEST_CASE(
    "a block with a sample time of its own runs at its hits only, its dt its own; the run stops at every rate's hits (#126)") {
  // A Ramp (slope 2) into a discrete PD on Δe/dt every 0.05 s, beside a PD on the clock (0.01 s): 2 = 0.1 / 0.05.
  const json graph = {{"nodes",
                       {{{"id", "ramp"}, {"type", "ramp"}, {"params", {{"slope", 2}}}},
                        {{"id", "slow"}, {"type", "dpd"}, {"params", {{"kp", 0}, {"kd", 1}, {"sample_time", 0.05}}}},
                        {{"id", "fast"}, {"type", "pd"}, {"params", {{"kp", 0}, {"kd", 1}}}},
                        {{"id", "twice"}, {"type", "gain"}, {"params", {{"k", 2}}}},
                        {{"id", "late"},
                         {"type", "dpd"},
                         {"params", {{"kp", 1}, {"kd", 0}, {"sample_time", 0.1}, {"sample_offset", 0.03}}}},
                        {{"id", "g"}, {"type", "graph"}},
                        {{"id", "h"}, {"type", "graph"}}}},
                      {"edges",
                       {{{"from", {"ramp", "y"}}, {"to", {"slow", "e"}}},
                        {{"from", {"ramp", "y"}}, {"to", {"fast", "e"}}},
                        {{"from", {"slow", "u"}}, {"to", {"twice", "u"}}},
                        {{"from", {"twice", "y"}}, {"to", {"g", "in"}}},
                        {{"from", {"ramp", "y"}}, {"to", {"late", "e"}}},
                        {{"from", {"late", "u"}}, {"to", {"h", "in"}}}}}};
  for (const auto& settings : {json{{"solver", "rk4"}}, json{{"solver", "rk45"}}}) {
    INFO(settings.dump());
    const auto run = sample_run(graph, settings, 2);
    CHECK(run.times["slow"] == json{{"kind", "discrete"}, {"period", 0.05}});
    CHECK(run.times["twice"] == json{{"kind", "discrete"}, {"period", 0.05}});  // inherited from the PD's rate
    CHECK(run.times["late"] == json{{"kind", "discrete"}, {"period", 0.1}, {"offset", 0.03}});
    CHECK(run.times["fast"] == json{{"kind", "discrete"}, {"period", 0.01}});
    for (const auto& [t, v] : run.by_node.at("g"))
      if (t > 0.04) REQUIRE_THAT(v, WithinAbs(4, 1e-9));  // 2 · Δe/dt, dt its own 0.05 s
    // 'late' holds e = 2t from its last hit, 0.03 + 0.1k
    for (const auto& [t, v] : run.by_node.at("h")) {
      const double last = t < 0.03 - 1e-9 ? -1 : 0.03 + 0.1 * std::floor((t - 0.03) / 0.1 + 1e-9);
      REQUIRE_THAT(v, WithinAbs(last < 0 ? 0 : 2 * last, 1e-9));
    }
    // every hit is a major step: 0.03, 0.13, … are sampled
    for (int k = 0; k < 19; ++k)
      CHECK(std::ranges::any_of(run.by_node.at("h"),
                                [&](const auto& s) { return std::abs(s.first - (0.03 + 0.1 * k)) < 1e-9; }));
  }
  // rk45 with only the Ramp and the rated blocks: no clock, so its steps stop at 0.05 and 0.03 + 0.1k, nowhere else needed
  json no_clock = graph;
  no_clock["nodes"].erase(2);  // the clock's PD
  no_clock["edges"].erase(1);
  const auto rk45 = sample_run(no_clock, {{"solver", "rk45"}}, 2);
  CHECK(rk45.by_node.at("h").size() < 120);  // not every 0.01 s
  CHECK(rk45.logged(
      "sample times: continuous, at rk45's steps: Ramp; discrete, every 0.05 s: Discrete PD, Gain; discrete, every 0.1 s (offset 0.03 s): Discrete PD"));
}

TEST_CASE("a discrete flow of its own rates steps from hit to hit (#126)") {
  const json graph = {
      {"nodes",
       {{{"id", "k"}, {"type", "constant"}, {"params", {{"value", 3}}}},
        {{"id", "every"}, {"type", "dpd"}, {"params", {{"kp", 1}, {"kd", 0}, {"sample_time", 0.25}}}},
        {{"id", "g"}, {"type", "graph"}}}},
      {"edges", {{{"from", {"k", "y"}}, {"to", {"every", "e"}}}, {{"from", {"every", "u"}}, {"to", {"g", "in"}}}}}};
  const auto run = sample_run(graph, {{"solver", "rk4"}}, 10);
  const auto& g = run.by_node.at("g");
  CHECK(g.size() == 41);  // 0, 0.25, …, 10
  for (std::size_t i = 0; i < g.size(); ++i) REQUIRE(std::abs(g[i].first - 0.25 * static_cast<double>(i)) < 1e-9);
  CHECK(run.logged(
      "sample times: discrete; discrete, every 0.25 s: Discrete PD; constant: Number (the run steps from hit to hit)"));
}

TEST_CASE("a discrete block on the clock runs at the clock's hits only, beside another rate's (#155 review)") {
  // t² into a PD on Δe/dt at the clock (0.01 s), and a discrete PD at 0.025 s whose hits fall between the clock's:
  // the clock's PD gives (t_k² − t_{k−1}²) / 0.01 = 2 t_k − 0.01 at each of its hits, and holds it between
  const json graph = {{"nodes",
                       {{{"id", "sq"}, {"type", "function"}, {"params", {{"f", "t * t"}}}},
                        {{"id", "clock"}, {"type", "pd"}, {"params", {{"kp", 0}, {"kd", 1}}}},
                        {{"id", "other"}, {"type", "dpd"}, {"params", {{"kp", 1}, {"kd", 0}, {"sample_time", 0.025}}}},
                        {{"id", "g"}, {"type", "graph"}},
                        {{"id", "h"}, {"type", "graph"}}}},
                      {"edges",
                       {{{"from", {"sq", "y"}}, {"to", {"clock", "e"}}},
                        {{"from", {"sq", "y"}}, {"to", {"other", "e"}}},
                        {{"from", {"clock", "u"}}, {"to", {"g", "in"}}},
                        {{"from", {"other", "u"}}, {"to", {"h", "in"}}}}}};
  const auto run = sample_run(graph, {{"solver", "rk4"}}, 1);
  CHECK(std::ranges::any_of(run.by_node.at("g"),
                            [](const auto& s) { return std::abs(s.first - 0.025) < 1e-9; }));  // off the clock
  for (const auto& [t, v] : run.by_node.at("g")) {
    const double tk = 0.01 * std::floor(t / 0.01 + 1e-9);
    REQUIRE_THAT(v, WithinAbs(tk < 0.005 ? 0.0 : 2 * tk - 0.01, 1e-9));
  }
}

TEST_CASE("a Model's discrete state: outside x, changed by its events, read by its equations (articula#183)") {
  // a Model's own: none by default; d1, d2… named by default; set_d() keeps its size
  const rig::Ball plain({});
  CHECK(plain.d().empty());
  CHECK(plain.discrete_states().empty());
  rig::CountingBall ball({{"stop", 1}});
  REQUIRE(ball.d() == tk::solve::State{0.0});
  CHECK(ball.states().size() == 2);  // x only: height and velocity
  REQUIRE(ball.discrete_states().size() == 1);
  CHECK(ball.discrete_states()[0].id == "bounces");
  ball.set_d({3.0});
  CHECK(ball.d() == tk::solve::State{3.0});
  CHECK_THROWS_AS(ball.set_d({1.0, 2.0}), std::invalid_argument);
  CHECK(ball.derivatives(0, {1.0, 0.0}, {})[1] == 0.0);  // past `stop` bounces: derivatives() reads d
  ball.set_d({0.0});
  CHECK(ball.derivatives(0, {1.0, 0.0}, {})[1] == -9.81);
  struct Two final : tk::Model {
    Two() : Model({1.0}) { discrete() = {0.0, 0.0}; }
    tk::solve::State derivatives(double, const tk::solve::State&, const tk::Values&) const override { return {0.0}; }
    tk::Values read() const override { return {}; }
    std::vector<tk::Entity> entities(const std::string&, double) const override { return {}; }
  };
  const Two two;
  REQUIRE(two.discrete_states().size() == 2);
  CHECK((two.discrete_states()[0].id == "d1" && two.discrete_states()[1].id == "d2" &&
         two.discrete_states()[0].unit.empty()));

  // in a run: each bounce counted by on_event; after the first (stop = 1) no gravity, so the ball rises steadily
  Collected out;
  const core::Station spec{.engine = "test", .catalog = &spring_catalog(), .run = {.duration = 1, .real_time = false}};
  const json station = {
      {"objects", {{{"id", "ball"}, {"type", "counting-ball"}, {"props", {{"h0", 1}, {"e", 0.8}, {"stop", 1}}}}}}};
  const json graph = {
      {"nodes",
       {{{"id", "ball"}, {"type", "counting-ball"}},
        {{"id", "gh"}, {"type", "graph"}},
        {{"id", "gn"}, {"type", "graph"}}}},
      {"edges",
       {{{"from", {"ball", "h"}}, {"to", {"gh", "in"}}}, {{"from", {"ball", "bounces"}}, {"to", {"gn", "in"}}}}}};
  REQUIRE(core::run("r", graph, station, spec, out.emit(), nullptr, {},
                    {{"solver", "rk45"}, {"solver_options", {{"rtol", 1e-9}, {"atol", 1e-12}, {"max_step", 0.02}}}}) ==
          "done");
  const double g = 9.81, t1 = std::sqrt(2 / g), v1 = g * t1;
  CHECK(out.last_signal("gn") == 1.0);
  CHECK_THAT(out.last_signal("gh"), WithinAbs(0.8 * v1 * (1 - t1), 1e-6));
}

TEST_CASE(
    "events: a ball bounces at the floor exactly, its step ended at the crossing; the bounce's apex as e² h0 (#114)") {
  Collected out;
  const core::Station spec{.engine = "test", .catalog = &spring_catalog(), .run = {.duration = 6, .real_time = false}};
  const json station = {{"objects", {{{"id", "ball"}, {"type", "ball"}, {"props", {{"h0", 1}, {"e", 0.8}}}}}}};
  const json graph = {{"nodes", {{{"id", "ball"}, {"type", "ball"}}, {{"id", "g"}, {"type", "graph"}}}},
                      {"edges", {{{"from", {"ball", "h"}}, {"to", {"g", "in"}}}}}};
  REQUIRE(core::run("r", graph, station, spec, out.emit(), nullptr, {},
                    {{"solver", "rk45"}, {"solver_options", {{"rtol", 1e-9}, {"atol", 1e-12}, {"max_step", 0.02}}}}) ==
          "done");
  std::vector<std::pair<double, double>> h;
  for (const auto& m : out.messages)
    if (m["type"] == "signal" && m["node"] == "g") h.emplace_back(m["t"], m["v"]);
  const double g = 9.81, t1 = std::sqrt(2 / g), v1 = g * t1, t2 = t1 + 2 * 0.8 * v1 / g;
  double lowest = 1, apex = 0;
  for (const auto& [t, v] : h) {
    lowest = std::min(lowest, v);
    if (t > t1 && t < t2) apex = std::max(apex, v);
  }
  CHECK(lowest > -1e-9);  // never through the floor, past its Zeno point (t1 (1 + e) / (1 − e) = 4.06 s) too
  CHECK(std::abs(h.back().first - 6) < 1e-9);  // and the run goes on to its end
  // the bounces come ever closer: from the tenth closer than 1e-6 s, taken at each step's end (#156 review)
  CHECK(std::ranges::any_of(out.messages, [](const json& m) {
    return m.value("text", "").find("ball's event 0 chatters at") != std::string::npos;
  }));
  // a step ends at each impact
  CHECK(std::ranges::any_of(h, [&](const auto& s) { return std::abs(s.first - t1) < 1e-9; }));
  CHECK(std::ranges::any_of(h, [&](const auto& s) { return std::abs(s.first - t2) < 1e-6; }));
  CHECK_THAT(apex, WithinAbs(0.64, 1e-3));  // the steps' samples near the top of e² h0
}

TEST_CASE("zero crossings: a Saturation's corner and an Integrator's limit end a step exactly (#114)") {
  // sin(πt) through a Saturation at 0.5: rk45 with no state steps every 0.2 s, but one ends at t = 1/6
  const json sat = {
      {"nodes",
       {{{"id", "sine"}, {"type", "sine"}, {"params", {{"frequency", 0.5}}}},
        {{"id", "sat"}, {"type", "saturation"}, {"params", {{"min", -0.5}, {"max", 0.5}}}},
        {{"id", "g"}, {"type", "graph"}}}},
      {"edges", {{{"from", {"sine", "y"}}, {"to", {"sat", "u"}}}, {{"from", {"sat", "y"}}, {"to", {"g", "in"}}}}}};
  const auto run = sample_run(sat, {{"solver", "rk45"}}, 2);
  for (const double corner : {1.0 / 6, 5.0 / 6, 7.0 / 6, 11.0 / 6})
    CHECK(std::ranges::any_of(run.by_node.at("g"), [&](const auto& s) { return std::abs(s.first - corner) < 1e-9; }));
  // ∫ sin(πt) limited to 0.5: a step lands where it reaches the limit, so at t = 2 it is 0.5 − 2/π to the tolerance
  const json limited = {
      {"nodes",
       {{{"id", "sine"}, {"type", "sine"}, {"params", {{"frequency", 0.5}}}},
        {{"id", "int"}, {"type", "integrator"}, {"params", {{"limit", 1}, {"lower", -1}, {"upper", 0.5}}}},
        {{"id", "g"}, {"type", "graph"}}}},
      {"edges", {{{"from", {"sine", "y"}}, {"to", {"int", "u"}}}, {{"from", {"int", "y"}}, {"to", {"g", "in"}}}}}};
  const auto lim = sample_run(limited, {{"solver", "rk45"}, {"solver_options", {{"rtol", 1e-9}, {"atol", 1e-12}}}}, 2);
  const double reach = std::acos(1 - std::numbers::pi / 2) / std::numbers::pi;  // (1 − cos πt)/π = 0.5
  CHECK(std::ranges::any_of(lim.by_node.at("g"), [&](const auto& s) { return std::abs(s.first - reach) < 1e-8; }));
  CHECK_THAT(lim.by_node.at("g").back().second, WithinAbs(0.5 - 2 / std::numbers::pi, 1e-6));
}

TEST_CASE("the run's state stays at its end: no solver step past the stop time (#114)") {
  // the spring (x = cos t) on rk4: its last log says x at t = 10, not one step later (cos 10.01 = −0.8336)
  const auto run = spring_run({{"solver", "rk4"}});
  CHECK(std::ranges::any_of(run.logs,
                            [](const json& m) { return m.value("text", "") == "spring-1: v = 0.544, x = -0.8391"; }));
}

TEST_CASE("the run's finish log reads a Model as at the stop time, what it works out in derivatives() too (#114)") {
  // a stopwatch on euler, dt 0.1 for 1 s: its state is x(1) = 1, and what its last derivatives() call saw is t = 1, not
  // t = 0.9, the last step's start (01-smart-thermostat-python's ambient temperature, read one step early)
  Collected out;
  const json station = {{"objects", {{{"id", "watch-1"}, {"type", "stopwatch"}}}}};
  const json graph = {{"nodes", {{{"id", "watch-1"}, {"type", "stopwatch"}}, {{"id", "g"}, {"type", "graph"}}}},
                      {"edges", {{{"from", {"watch-1", "seen"}}, {"to", {"g", "in"}}}}}};
  const core::Station spec{
      .engine = "test", .catalog = &spring_catalog(), .run = {.dt = 0.1, .duration = 1, .real_time = false}};
  REQUIRE(core::run("r", graph, station, spec, out.emit(), nullptr, {}, {{"solver", "euler"}}) == "done");
  std::vector<std::string> logs;
  for (const auto& m : out.messages)
    if (m["type"] == "log") logs.push_back(m.value("text", ""));
  INFO(json(logs).dump());
  CHECK(std::ranges::find(logs, "watch-1: seen = 1, x = 1") != logs.end());
}

TEST_CASE("an Integrator's reset is an event: on an adaptive solver it lands where the reset rises (#156 review)") {
  // A Number 1 into an Integrator reset by a Step at 1.03 s, on rk45 (steps of 0.2 s): y = t − 1.03 after it, exactly
  const json graph = {{"nodes",
                       {{{"id", "one"}, {"type", "constant"}},
                        {{"id", "at"}, {"type", "step"}, {"params", {{"at", 1.03}}}},
                        {{"id", "int"}, {"type", "integrator"}},
                        {{"id", "g"}, {"type", "graph"}}}},
                      {"edges",
                       {{{"from", {"one", "y"}}, {"to", {"int", "u"}}},
                        {{"from", {"at", "y"}}, {"to", {"int", "reset"}}},
                        {{"from", {"int", "y"}}, {"to", {"g", "in"}}}}}};
  const auto run = sample_run(graph, {{"solver", "rk45"}, {"solver_options", {{"rtol", 1e-9}, {"atol", 1e-12}}}}, 2);
  CHECK(std::ranges::any_of(run.by_node.at("g"), [](const auto& s) { return std::abs(s.first - 1.03) < 1e-9; }));
  CHECK_THAT(run.by_node.at("g").back().second, WithinAbs(2 - 1.03, 1e-9));
}

TEST_CASE("a story's until is an event: it leaves exactly where until turns, its integrated output there (#126)") {
  // Start → [Number 1 → Integrator → Threshold 0.7345 → until] → Wait 0.3 s → Stop, on rk45 and rk4:
  // the story leaves where y crosses 0.7345, between clock steps; its output holds that value.
  const json graph = {{"nodes",
                       {{{"id", "start"}, {"type", "start"}},
                        {{"id", "one"}, {"type", "constant"}},
                        {{"id", "int"}, {"type", "integrator"}},
                        {{"id", "over"}, {"type", "threshold"}, {"params", {{"level", 0.7345}}}},
                        {{"id", "wait"}, {"type", "wait"}, {"params", {{"seconds", 0.3}}}},
                        {{"id", "stop"}, {"type", "stop"}},
                        {{"id", "g"}, {"type", "graph"}}}},
                      {"edges",
                       {{{"from", {"start", "next"}}, {"to", {"fill", "in"}}},
                        {{"from", {"fill", "next"}}, {"to", {"wait", "in"}}},
                        {{"from", {"wait", "next"}}, {"to", {"stop", "in"}}},
                        {{"from", {"one", "y"}}, {"to", {"int", "u"}}},
                        {{"from", {"int", "y"}}, {"to", {"over", "u"}}},
                        {{"from", {"over", "y"}}, {"to", {"fill", "until"}}},
                        {{"from", {"int", "y"}}, {"to", {"g", "in"}}}}},
                      {"groups", {{{"id", "fill"}, {"kind", "story"}, {"nodes", {"one", "int", "over"}}}}}};
  for (const auto& settings : {json{{"solver", "rk45"}}, json{{"solver", "rk4"}}}) {
    INFO(settings.dump());
    const auto run = sample_run(graph, settings, 5);
    const auto& g = run.by_node.at("g");
    REQUIRE_FALSE(g.empty());
    CHECK_THAT(g.back().second, WithinAbs(0.7345, 1e-9));  // held where it left: at the crossing, not a step past it
    // a step of the run ends at the crossing, t = 0.7345 (from Start at 0), between clock steps
    CHECK(std::ranges::any_of(g, [](const auto& s) { return std::abs(s.first - 0.7345) < 1e-9; }));
  }
}

TEST_CASE("a story's continuous states hold while no path is at it, and go on when one comes back (#126)") {
  // Start → Repeat ×2 → [Number 1 → Integrator, 0.5 s] → Wait 0.25 s → back to Repeat → Stop: y climbs 0.5 in
  // each visit, and holds through the Wait.
  const json graph = {
      {"nodes",
       {{{"id", "start"}, {"type", "start"}},
        {{"id", "rep"}, {"type", "repeat"}, {"params", {{"times", 2}}}},
        {{"id", "one"}, {"type", "constant"}},
        {{"id", "int"}, {"type", "integrator"}},
        {{"id", "wait"}, {"type", "wait"}, {"params", {{"seconds", 0.25}}}},
        {{"id", "stop"}, {"type", "stop"}},
        {{"id", "g"}, {"type", "graph"}}}},
      {"edges",
       {{{"from", {"start", "next"}}, {"to", {"rep", "in"}}},
        {{"from", {"rep", "loop"}}, {"to", {"climb", "in"}}},
        {{"from", {"climb", "next"}}, {"to", {"wait", "in"}}},
        {{"from", {"wait", "next"}}, {"to", {"rep", "in"}}},
        {{"from", {"rep", "done"}}, {"to", {"stop", "in"}}},
        {{"from", {"one", "y"}}, {"to", {"int", "u"}}},
        {{"from", {"int", "y"}}, {"to", {"g", "in"}}}}},
      {"groups", {{{"id", "climb"}, {"kind", "story"}, {"nodes", {"one", "int"}}, {"params", {{"seconds", 0.5}}}}}}};
  const auto run = sample_run(graph, {{"solver", "rk45"}}, 5);
  const auto& g = run.by_node.at("g");
  REQUIRE_FALSE(g.empty());
  // its last pass each visit is a clock step before its end: 0.49, then from its state 0.5 on, 0.99
  CHECK_THAT(g.back().second, WithinAbs(0.99, 1e-9));
  const auto held = std::ranges::count_if(g, [](const auto& s) { return std::abs(s.second - 0.49) < 1e-9; });
  CHECK(held > 20);  // through the Wait (0.25 s at 0.01 s), not climbing
}

// ---- Simulink's discrete and switching blocks (#126, approved by the owner) ----

namespace {

// `block` fed by `source`'s y, into a Graph `g`: its samples.
Samples through(const json& source, const json& block, const std::string& port, const json& settings, double duration) {
  return sample_run({{"nodes", {source, block, {{"id", "g"}, {"type", "graph"}}}},
                     {"edges",
                      {{{"from", {source["id"], "y"}}, {"to", {block["id"], port}}},
                       {{"from", {block["id"], "y"}}, {"to", {"g", "in"}}}}}},
                    settings, duration);
}
// the last hit of period T at or before t
double last_hit(double t, double T) { return T * std::floor(t / T + 1e-9); }

}  // namespace

TEST_CASE("Unit delay, Zero-order hold, Discrete integrator and Rate transition at their own rates, exactly (#126)") {
  const json ramp = {{"id", "r"}, {"type", "ramp"}};
  const json sine = {{"id", "s"}, {"type", "sine"}, {"params", {{"frequency", 0.5}}}};
  const json one = {{"id", "k"}, {"type", "constant"}};
  const auto all = [](const Samples& run, const std::function<double(double)>& exact) {
    for (const auto& [t, v] : run.by_node.at("g")) REQUIRE_THAT(v, WithinAbs(exact(t), 1e-9));
    return run.by_node.at("g").size();
  };
  // z⁻¹ every 0.1 s: the Ramp at the previous hit, 0 before
  CHECK(all(through(ramp, {{"id", "d"}, {"type", "unit_delay"}, {"params", {{"sample_time", 0.1}}}}, "u",
                    {{"solver", "rk4"}}, 1),
            [](double t) { return std::max(0.0, last_hit(t, 0.1) - 0.1); }) == 101);
  // ZOH every 0.25 s: sin(πt) at the last hit
  CHECK(all(through(sine, {{"id", "z"}, {"type", "zoh"}, {"params", {{"sample_time", 0.25}}}}, "u", {{"solver", "rk4"}},
                    2),
            [](double t) { return std::sin(std::numbers::pi * last_hit(t, 0.25)); }) == 201);
  // forward Euler of 1 every 0.1 s: the sum before this hit's input, 0.1·k (a Number and it: nothing continuous or
  // on the clock, so the run steps from hit to hit)
  CHECK(all(through(one, {{"id", "i"}, {"type", "discrete_integrator"}, {"params", {{"sample_time", 0.1}}}}, "u",
                    {{"solver", "rk4"}}, 1),
            [](double t) { return last_hit(t, 0.1); }) == 11);
  // Rate transition every 0.2 s: hold (the Ramp at the last hit), delay (at the hit before, 0 first)
  CHECK(all(through(ramp, {{"id", "rt"}, {"type", "rate_transition"}, {"params", {{"sample_time", 0.2}}}}, "u",
                    {{"solver", "rk4"}}, 1),
            [](double t) { return last_hit(t, 0.2); }) == 101);
  CHECK(all(through(ramp,
                    {{"id", "rt"}, {"type", "rate_transition"}, {"params", {{"sample_time", 0.2}, {"mode", "delay"}}}},
                    "u", {{"solver", "rk4"}}, 1),
            [](double t) { return std::max(0.0, last_hit(t, 0.2) - 0.2); }) == 101);
}

TEST_CASE(
    "Relay, Pulse and Signal switch: a step ends at each switch, and what integrates them is exact, on any solver (#126)") {
  // Each switches only at a major step (a mode, held at the solver's minor steps, #158 review), and a crossing ends a
  // step where it switches: on rk4 and Euler (the clock's 0.01 s, edges between) as on rk45.
  for (const auto& settings : {json{{"solver", "rk4"}}, json{{"solver", "euler"}},
                               json{{"solver", "rk45"}, {"solver_options", {{"rtol", 1e-9}, {"atol", 1e-12}}}}}) {
    INFO(settings.dump());
    const auto stepped_at = [](const Samples& run, double t) {
      return std::ranges::any_of(run.by_node.at("g"), [&](const auto& s) { return std::abs(s.first - t) < 1e-9; });
    };
    // sin(πt) → Relay (on at 0.5, off at −0.5, 1 or 0) → Integrator: on over [1/6, 7/6) and [13/6, 2.5]
    const json relay = {{"nodes",
                         {{{"id", "s"}, {"type", "sine"}, {"params", {{"frequency", 0.5}}}},
                          {{"id", "relay"}, {"type", "relay"}, {"params", {{"on_at", 0.5}, {"off_at", -0.5}}}},
                          {{"id", "int"}, {"type", "integrator"}},
                          {{"id", "g"}, {"type", "graph"}}}},
                        {"edges",
                         {{{"from", {"s", "y"}}, {"to", {"relay", "u"}}},
                          {{"from", {"relay", "y"}}, {"to", {"int", "u"}}},
                          {{"from", {"int", "y"}}, {"to", {"g", "in"}}}}}};
    const auto r = sample_run(relay, settings, 2.5);
    for (const double edge : {1.0 / 6, 7.0 / 6, 13.0 / 6}) CHECK(stepped_at(r, edge));
    CHECK_THAT(r.by_node.at("g").back().second, WithinAbs(1.0 + (2.5 - 13.0 / 6), 1e-6));
    // Pulse (2 for 30 % of each 1 s, from 0.2033 s) → Integrator: 0.6 a period; 3 s: three whole pulses
    const json pulse = {
        {"nodes",
         {{{"id", "p"},
           {"type", "pulse"},
           {"params", {{"amplitude", 2}, {"period", 1}, {"width", 30}, {"delay", 0.2033}}}},
          {{"id", "int"}, {"type", "integrator"}},
          {{"id", "g"}, {"type", "graph"}}}},
        {"edges", {{{"from", {"p", "y"}}, {"to", {"int", "u"}}}, {{"from", {"int", "y"}}, {"to", {"g", "in"}}}}}};
    const auto p = sample_run(pulse, settings, 3);
    for (const double edge : {0.2033, 0.5033, 1.2033, 1.5033, 2.2033, 2.5033}) CHECK(stepped_at(p, edge));
    CHECK_THAT(p.by_node.at("g").back().second, WithinAbs(1.8, 1e-6));
    // a pulse shorter than an adaptive step (5 % of 1 s, 10 s: 0.5): its edges are breakpoints, so each ends a step
    // where no crossing would see a pulse whole inside one (#158 review: rk45 gave 0.05)
    json narrow = pulse;
    narrow["nodes"][0]["params"] = {{"amplitude", 1}, {"period", 1}, {"width", 5}, {"delay", 0.5}};
    const auto n = sample_run(narrow, settings, 10);
    for (const double edge : {0.5, 0.55, 5.5, 5.55, 9.5, 9.55}) CHECK(stepped_at(n, edge));
    CHECK_THAT(n.by_node.at("g").back().second, WithinAbs(0.5, 1e-6));
    // Signal switch: 1 while sin(πt) ≥ 0.5, else −1, integrated: 1/3 at 1 s (1/6 to 1 on −1… 1/6 at −1, then 2/3 at
    // +1 up to 5/6, then 1/6 at −1), and 2/3 − 4/3 over 2 s
    const json sw = {{"nodes",
                      {{{"id", "s"}, {"type", "sine"}, {"params", {{"frequency", 0.5}}}},
                       {{"id", "plus"}, {"type", "constant"}, {"params", {{"value", 1}}}},
                       {{"id", "minus"}, {"type", "constant"}, {"params", {{"value", -1}}}},
                       {{"id", "sw"}, {"type", "signal_switch"}, {"params", {{"threshold", 0.5}}}},
                       {{"id", "int"}, {"type", "integrator"}},
                       {{"id", "g"}, {"type", "graph"}}}},
                     {"edges",
                      {{{"from", {"plus", "y"}}, {"to", {"sw", "u1"}}},
                       {{"from", {"s", "y"}}, {"to", {"sw", "u2"}}},
                       {{"from", {"minus", "y"}}, {"to", {"sw", "u3"}}},
                       {{"from", {"sw", "y"}}, {"to", {"int", "u"}}},
                       {{"from", {"int", "y"}}, {"to", {"g", "in"}}}}}};
    const auto w = sample_run(sw, settings, 2);
    for (const double edge : {1.0 / 6, 5.0 / 6}) CHECK(stepped_at(w, edge));
    for (const auto& [t, v] : w.by_node.at("g"))
      if (std::abs(t - 1) < 1e-9) CHECK_THAT(v, WithinAbs(1.0 / 3, 1e-6));
    CHECK_THAT(w.by_node.at("g").back().second, WithinAbs(2.0 / 3 - 4.0 / 3, 1e-6));
  }
}

TEST_CASE(
    "Step, Ramp and Square: a step ends at each jump or corner, and what integrates them is exact, on any solver (#126)") {
  const auto into_integrator = [](json source) {
    source["id"] = "s";
    return json{
        {"nodes", {source, {{"id", "int"}, {"type", "integrator"}}, {{"id", "g"}, {"type", "graph"}}}},
        {"edges", {{{"from", {"s", "y"}}, {"to", {"int", "u"}}}, {{"from", {"int", "y"}}, {"to", {"g", "in"}}}}}};
  };
  const auto stepped_at = [](const Samples& run, double t) {
    return std::ranges::any_of(run.by_node.at("g"), [&](const auto& s) { return std::abs(s.first - t) < 1e-9; });
  };
  for (const auto& settings : {json{{"solver", "rk4"}}, json{{"solver", "euler"}},
                               json{{"solver", "rk45"}, {"solver_options", {{"rtol", 1e-9}, {"atol", 1e-12}}}}}) {
    INFO(settings.dump());
    const bool euler = settings["solver"] == "euler";
    // Step to 2 at 0.2033 s (off the clock): 2 (3 − 0.2033)
    const auto step =
        sample_run(into_integrator({{"type", "step"}, {"params", {{"at", 0.2033}, {"value", 2}}}}), settings, 3);
    CHECK(stepped_at(step, 0.2033));
    CHECK_THAT(step.by_node.at("g").back().second, WithinAbs(2 * (3 - 0.2033), 1e-6));
    // Ramp from 0.2033 s: (3 − 0.2033)² / 2 (Euler is first order on the ramp itself, so only its corner is checked)
    const auto ramp = sample_run(into_integrator({{"type", "ramp"}, {"params", {{"start", 0.2033}}}}), settings, 3);
    CHECK(stepped_at(ramp, 0.2033));
    if (!euler) CHECK_THAT(ramp.by_node.at("g").back().second, WithinAbs((3 - 0.2033) * (3 - 0.2033) / 2, 1e-6));
    // Square at 1.3 Hz (an edge every 1/2.6 s) and with a 0.74 s period (every 0.37 s, where the edges computed as
    // 0.37·k come a rounding short of where frac(frequency·t) turns: #165 review), integrated half period by half
    // period up to 2.75 s
    for (const double frequency : {1.3, 1 / 0.74}) {
      INFO(frequency << " Hz");
      const auto square =
          sample_run(into_integrator({{"type", "square"}, {"params", {{"frequency", frequency}}}}), settings, 2.75);
      const double half = 0.5 / frequency;
      double exact = 0;
      for (int k = 0; k * half < 2.75; ++k)
        exact += (k % 2 == 0 ? 1 : -1) * (std::min(2.75, (k + 1) * half) - k * half);
      for (int k = 1; k * half < 2.75; ++k) CHECK(stepped_at(square, k * half));
      CHECK_THAT(square.by_node.at("g").back().second, WithinAbs(exact, 1e-6));
    }
    // and a Step on the clock (at 0.5 s)
    const auto on_clock =
        sample_run(into_integrator({{"type", "step"}, {"params", {{"at", 0.5}, {"value", 2}}}}), settings, 3);
    CHECK_THAT(on_clock.by_node.at("g").back().second, WithinAbs(2 * (3 - 0.5), 1e-6));
  }
}

// paperboat#663: the engine's news goes to the page as `engine.event`; Podman's machine is made only when the page asks
// (`engine.machine`), each line of the command a `machine.progress`, its end a `machine.done`.
TEST_CASE("engine.event reaches the page; engine.machine makes the machine on the key and says each line and the end",
          "[session]") {
  namespace fs = std::filesystem;
  const core::Station station{.engine = "test", .catalog = &rig::catalog(), .run = {.real_time = false}};
  std::mutex mutex;
  std::vector<json> sent;
  core::Session session(station, [&](const std::string& text) {
    std::lock_guard lock(mutex);
    receive(sent, text);
  });
  const auto events = [&](const char* name) {
    std::lock_guard lock(mutex);
    std::vector<json> out;
    for (const json& m : sent)
      if (m.value("type", "") == "engine.event" && m["event"].value("event", "") == name) out.push_back(m["event"]);
    return out;
  };
  const auto wait_for = [&](const char* name) {
    for (int i = 0; i < 200 && events(name).empty(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(25));
    return events(name);
  };
  session.engine_event({{"event", "engine.starting"}, {"engine", "podman"}});
  REQUIRE(events("engine.starting").size() == 1);
  CHECK(events("engine.starting")[0]["engine"] == "podman");
  // nothing makes the machine unasked: a machine_missing event is only said
  session.engine_event({{"event", "engine.machine_missing"}, {"engine", "podman"}});
  CHECK(events("machine.progress").empty());

  const fs::path dir = fs::temp_directory_path() / ("pb-machine-" + std::to_string(::getpid()));
  fs::create_directories(dir);
  const fs::path cli = dir / "paperboat";
  std::ofstream(cli) << "#!/bin/sh\n[ \"$*\" = \"runtime machine init\" ] || exit 2\n"
                        "echo \"Downloading the machine image (936 MB)\"\n[ -n \"$FAKE_MACHINE_FAIL\" ] && "
                        "{ echo \"paperboat: no network\" >&2; exit 1; }\necho \"The machine is ready\"\n";
  fs::permissions(cli, fs::perms::owner_all);
  ::setenv("PAPERBOAT_BIN", cli.c_str(), 1);
  session.on_message(json{{"type", "engine.machine"}}.dump());
  const auto done = wait_for("machine.done");
  REQUIRE(done.size() == 1);
  CHECK(done[0]["ok"] == true);
  const auto lines = events("machine.progress");
  REQUIRE(lines.size() == 2);
  CHECK(lines[0]["line"] == "Downloading the machine image (936 MB)");
  CHECK(lines[1]["line"] == "The machine is ready");

  // failed: its last line is why
  ::setenv("FAKE_MACHINE_FAIL", "1", 1);
  session.on_message(json{{"type", "engine.machine"}}.dump());
  for (int i = 0; i < 200 && events("machine.done").size() < 2; ++i)
    std::this_thread::sleep_for(std::chrono::milliseconds(25));
  ::unsetenv("FAKE_MACHINE_FAIL");
  ::unsetenv("PAPERBOAT_BIN");
  REQUIRE(events("machine.done").size() == 2);
  CHECK(events("machine.done")[1]["ok"] == false);
  CHECK(events("machine.done")[1]["error"] == "paperboat: no network");
  fs::remove_all(dir);
}
