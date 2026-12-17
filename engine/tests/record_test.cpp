// Run records (#277): what --record keeps, and how it fails when it cannot.

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <optional>
#include <sstream>
#include <string>

#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include "paperboat/core/server.hpp"
#include "paperboat/core/record.hpp"
#include "rig.hpp"

namespace core = paperboat::core;
namespace fs = std::filesystem;
using core::json;
using Catch::Matchers::ContainsSubstring;

namespace {

fs::path fresh_dir(const char* name) {
  const fs::path dir = fs::temp_directory_path() / name;
  std::error_code ec;
  fs::remove_all(dir, ec);
  return dir;
}

json read_json(const fs::path& path) {
  std::ifstream in(path);
  json value;
  in >> value;
  return value;
}

void set_env(const char* name, const std::string& value) {
#if defined(_WIN32)
  _putenv_s(name, value.c_str());
#else
  setenv(name, value.c_str(), 1);
#endif
}

void unset_env(const char* name) {
#if defined(_WIN32)
  _putenv_s(name, "");
#else
  unsetenv(name);
#endif
}

}  // namespace

TEST_CASE("a run record keeps the mode of the record.json it writes over, and never replaces a read-only one (#608)") {
  const fs::path dir = fresh_dir("paperboat_record_mode_test");
  const fs::path path = dir / "record.json";
  const auto run = [&] {
    core::RunRecord record({.dir = dir, .tool_version = "test-1.0", .command = "", .station_version = ""}, "rig",
                           json::object());
    record.add({{"type", "run.started"}, {"run", "run-1"}});
    record.add({{"type", "run.finished"}, {"run", "run-1"}, {"status", "done"}});
  };
  const fs::perms mine = fs::perms::owner_read | fs::perms::owner_write;
  run();
  fs::permissions(path, mine);
  run();
  CHECK((fs::status(path).permissions() == mine));

  std::ofstream(path, std::ios::trunc) << "an earlier run";
  fs::permissions(path, fs::perms::owner_read);
  CHECK_THROWS_WITH(run(), Catch::Matchers::ContainsSubstring("record.json is read-only"));
  CHECK((fs::status(path).permissions() == fs::perms::owner_read));
  std::ifstream in(path);
  CHECK(std::string(std::istreambuf_iterator<char>(in), {}) == "an earlier run");
  fs::permissions(path, mine);
  fs::remove_all(dir);
}

TEST_CASE("a run record keeps the request, every signal and the Station's motion (#277)") {
  const fs::path dir = fresh_dir("paperboat_record_test");
  const json request = {
      {"graph", {{"nodes", json::array({{{"id", "c"}, {"type", "constant"}}})}, {"edges", json::array()}}},
      {"station", {{"objects", json::array({{{"id", "mass"}}})}}},
      {"variables", json::array({{{"name", "level"}, {"value", 5}}})},
      {"settings", {{"duration", 1.0}}},
  };

  core::RunRecord record(
      {.dir = dir, .tool_version = "test-1.0", .command = "paperboat run --record out", .station_version = "0.2.0"},
      "rig", request);
  record.add({{"type", "run.started"}, {"run", "run-1"}});
  record.add({{"type", "signal"}, {"node", "show"}, {"t", 0.25}, {"v", 10.0}});
  record.add({{"type", "signal"}, {"node", "scope"}, {"port", "a"}, {"t", 0.5}, {"v", 2.5}});
  record.add({{"type", "scene"},
              {"entities", json::array({{{"id", "mass"}, {"shape", "box"}, {"pos", json::array({0, 0, 0})}}})}});
  record.add({{"type", "scene.patch"}, {"entities", json::array({{{"id", "mass"}, {"pos", json::array({1, 0, 0})}}})}});
  record.add({{"type", "run.finished"}, {"run", "run-1"}, {"status", "done"}});

  REQUIRE(record.finished());
  const fs::path path = dir / "record.json";
  REQUIRE(fs::is_regular_file(path));
  REQUIRE_FALSE(fs::exists(dir / "record.json.tmp"));
  const json saved = read_json(path);
  CHECK(saved.at("paperboat") == 0);
  CHECK(saved.at("run").at("id") == "run-1");
  CHECK(saved.at("run").at("status") == "done");
  CHECK(saved.at("run").at("started").get<std::string>().ends_with("Z"));
  CHECK(saved.at("station").at("name") == "rig");
  CHECK(saved.at("station").at("version") == "0.2.0");
  CHECK(saved.at("tool_versions").at("paperboat") == "test-1.0");
  CHECK(saved.at("command") == "paperboat run --record out");
  CHECK(saved.at("flow").at("nodes").size() == 1);
  CHECK(saved.at("station_objects").at("objects").size() == 1);
  CHECK(saved.at("variables").at(0).at("name") == "level");
  CHECK(saved.at("signals").size() == 2);
  CHECK(saved.at("signals").at(1).at("v") == 2.5);
  CHECK(saved.at("signals").at(1).at("port") == "a");
  CHECK(saved.at("scene").at("base").size() == 1);
  CHECK(saved.at("scene").at("frames").at(0).at("t") == 0.5);
  CHECK(saved.at("scene").at("frames").at(0).at("entities").at(0).at("pos").at(0) == 1);
}

TEST_CASE("a record's scene frames carry their own t, with no signal or before one (#289)") {
  const fs::path dir = fresh_dir("paperboat_record_scene_t");
  core::RunRecord record({.dir = dir, .tool_version = {}, .command = {}, .station_version = {}}, "rig", json::object());
  const auto patch = [&](std::optional<double> t, double x) {
    json m = {{"type", "scene.patch"}, {"entities", json::array({{{"id", "bob"}, {"pos", json::array({x, 0, 0})}}})}};
    if (t) m["t"] = *t;
    record.add(m);
  };
  record.add({{"type", "run.started"}, {"run", "r"}});
  record.add({{"type", "scene"},
              {"entities", json::array({{{"id", "bob"}, {"shape", "sphere"}, {"pos", json::array({0, 0, 0})}}})}});
  patch(0.25, 1);  // a flow with no Scope: no signal ever says the time
  patch(0.75, 2);
  record.add({{"type", "signal"}, {"node", "show"}, {"t", 2.0}, {"v", 1.0}});
  patch(1.0, 3);  // its own t, not the last signal's
  patch(std::nullopt, 4);  // no t: the run clock as the messages say it, as before
  record.add({{"type", "run.finished"}, {"run", "r"}, {"status", "failed"}});

  const json frames = read_json(dir / "record.json").at("scene").at("frames");
  REQUIRE(frames.size() == 4);
  CHECK(frames.at(0).at("t") == 0.25);
  CHECK(frames.at(1).at("t") == 0.75);
  CHECK(frames.at(2).at("t") == 1.0);
  CHECK(frames.at(3).at("t") == 2.0);
}

TEST_CASE("a record's scene keeps the replay's budget: the first and last frames stay (#289)") {
  const fs::path dir = fresh_dir("paperboat_record_scene_budget");
  core::RunRecord record({.dir = dir, .tool_version = {}, .command = {}, .station_version = {}}, "rig", json::object());
  record.budget(8, std::size_t{1} << 30);
  record.add({{"type", "run.started"}, {"run", "r"}});
  record.add({{"type", "scene"},
              {"entities", json::array({{{"id", "a"}, {"shape", "box"}, {"pos", json::array({0, 0, 0})}},
                                        {{"id", "b"}, {"shape", "box"}, {"pos", json::array({0, 0, 0})}}})}});
  for (int i = 1; i <= 100; ++i)
    record.add({{"type", "scene.patch"},
                {"t", i * 0.1},
                {"entities", json::array({{{"id", i % 3 ? "a" : "b"},
                                           {"pos", i % 3 ? json::array({i, 0, 0}) : json::array({0, i, 0})}}})}});
  record.add({{"type", "run.finished"}, {"run", "r"}, {"status", "done"}});

  const json saved = read_json(dir / "record.json");
  const json& frames = saved.at("scene").at("frames");
  CHECK(frames.size() <= 8);
  CHECK(saved.at("scene").at("thinned").get<int>() > 1);
  CHECK(frames.front().at("t").get<double>() == Catch::Approx(0.1));
  CHECK(frames.back().at("t").get<double>() == Catch::Approx(10.0));
  // the last frame holds every entity's last move since the frame before it
  json last = json::object();
  for (const auto& f : frames)
    for (const auto& e : f.at("entities")) last[e.at("id").get<std::string>()] = e.at("pos");
  CHECK(last.at("a") == json::array({100, 0, 0}));
  CHECK(last.at("b") == json::array({0, 99, 0}));
}

TEST_CASE("a record that cannot be written says so by name (#277)") {
  const fs::path dir = fresh_dir("paperboat_record_blocked");
  fs::create_directories(dir.parent_path());
  {
    std::ofstream(dir) << "not a directory";
  }
  core::RunRecord record({.dir = dir, .tool_version = {}, .command = {}, .station_version = {}}, "rig", json::object());
  CHECK_THROWS_WITH(record.write(), ContainsSubstring("cannot create record directory"));
  std::error_code ec;
  fs::remove(dir, ec);
}

TEST_CASE("PAPERBOAT_RECORD is what asks for a record (#277)") {
  unset_env("PAPERBOAT_RECORD");
  CHECK_FALSE(core::record_meta_from_env().has_value());

  const fs::path dir = fresh_dir("paperboat_record_env");
  set_env("PAPERBOAT_RECORD", dir.string());
  set_env("PAPERBOAT_VERSION", "9.9.9");
  set_env("PAPERBOAT_COMMAND", "paperboat run --record here");
  set_env("PAPERBOAT_STATION_VERSION", "1.2.3");
  const auto meta = core::record_meta_from_env();
  REQUIRE(meta.has_value());
  CHECK(meta->dir == dir);
  CHECK(meta->tool_version == "9.9.9");
  CHECK(meta->command == "paperboat run --record here");
  CHECK(meta->station_version == "1.2.3");

  unset_env("PAPERBOAT_RECORD");
  unset_env("PAPERBOAT_VERSION");
  unset_env("PAPERBOAT_COMMAND");
  unset_env("PAPERBOAT_STATION_VERSION");
}

TEST_CASE("a headless --run keeps its record too (#277)") {
  const fs::path dir = fresh_dir("paperboat_record_headless");
  set_env("PAPERBOAT_RECORD", dir.string());
  set_env("PAPERBOAT_VERSION", "test-headless");

  const core::Station station{
      .engine = "rig", .catalog = &rig::catalog(), .run = {.mode = core::RunSettings::Mode::Once, .real_time = false}};
  std::ostringstream out;
  CHECK(core::run_starter(station, out, std::vector<std::pair<std::string, std::string>>{}) == "done");

  unset_env("PAPERBOAT_RECORD");
  unset_env("PAPERBOAT_VERSION");

  const fs::path path = dir / "record.json";
  REQUIRE(fs::is_regular_file(path));
  const json saved = read_json(path);
  CHECK(saved.at("run").at("id") == "run-1");
  CHECK(saved.at("run").at("status") == "done");
  CHECK(saved.at("tool_versions").at("paperboat") == "test-headless");
  CHECK(saved.at("signals").is_array());
}

TEST_CASE("a headless --psf runs one flow alike in format 0 and format 1, overrides applied (#253)") {
  const auto& catalog = rig::catalog();
  const json graph = json::parse(catalog.graph);
  json objects = json::parse(catalog.station);
  objects["objects"][0]["props"]["mass"] = 4;  // the slider, four times heavier
  const json format0 = {
      {"paperboat", 0}, {"station", "rig"}, {"flow", graph}, {"station_objects", objects}, {"run", {{"duration", 1}}}};
  const json format1 = {{"paperboat", 1},
                        {"station", {{"name", "rig"}}},
                        {"overrides", {{"objects", {{"slider-1", {{"props", {{"mass", 4}}}}}}}}},
                        {"flow", graph},
                        {"run", {{"duration", 1}}}};
  const auto record_of = [&](const json& psf, const char* name) {
    const fs::path dir = fresh_dir(name);
    set_env("PAPERBOAT_RECORD", dir.string());
    core::Station station{
        .engine = "rig", .catalog = &catalog, .run = {.mode = core::RunSettings::Mode::Clock, .real_time = false}};
    station.initial_psf = psf;
    std::ostringstream out;
    CHECK(core::run_starter(station, out, std::vector<std::pair<std::string, std::string>>{}) == "done");
    unset_env("PAPERBOAT_RECORD");
    json saved = read_json(dir / "record.json");
    saved.erase("run");  // its times
    return saved;
  };
  const json plain = record_of(json::object(), "paperboat_psf_plain");
  const json zero = record_of(format0, "paperboat_psf_format0");
  const json one = record_of(format1, "paperboat_psf_format1");
  CHECK(one.at("station_objects").at("objects").at(0).at("props").at("mass") == 4);
  CHECK(one == zero);
  CHECK(one.at("signals") != plain.at("signals"));  // the heavier slider moves otherwise
  CHECK_FALSE(one.contains("left_out"));
  json misfit = format1;
  misfit["overrides"]["objects"]["slider-1"]["props"]["colour"] = 1;
  CHECK(record_of(misfit, "paperboat_psf_misfit").at("left_out") ==
        json::array({"objects.slider-1.colour: slider-1 has no property colour"}));
}
