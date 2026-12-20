#include <algorithm>
#include <cmath>
#include <limits>
#include <string>
#include <utility>
#include <vector>

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include "paperboat/core/system.hpp"
#include "paperboat/system.h"
#include "paperboat/toolkit/series_data.hpp"
#include "rig.hpp"

namespace core = paperboat::core;
namespace tk = paperboat::toolkit;
using Catch::Matchers::ContainsSubstring;

namespace {

// Report what this instance actually received when the run evaluates it.
struct Probe final : tk::Block, tk::SeriesSource {
  explicit Probe(tk::SeriesData& seen) : observed(seen) {}
  tk::SeriesData& observed;
  tk::SeriesData samples;

  std::size_t data_columns() const override { return 2; }
  void set_data(tk::SeriesData data) override { samples = std::move(data); }
  tk::Values step(const tk::Context&, const tk::Values&) override {
    observed = samples;
    return {{"y", samples.values.at(0)}};
  }
  double next_breakpoint(double t) const override {
    const auto it = std::upper_bound(samples.times.begin(), samples.times.end(), t);
    return it == samples.times.end() ? tk::Block::next_breakpoint(t) : *it;
  }
};

struct Flow {
  tk::SeriesData observed;
  std::string file;
  tk::Registry registry = rig::registry();
  tk::Catalog catalog;
  core::Station station;

  Flow() {
    tk::Template probe;
    probe.name = "rig/probe";
    probe.def = {.type = "probe",
                 .label = "Probe",
                 .kind = tk::Kind::Source,
                 .outputs = {{"y"}},
                 .params = {{.id = "file", .type = "file"}},
                 .sample_time = "continuous"};
    probe.make = [this](const tk::Values&, const tk::Config& config) {
      file = config.at("file");
      return std::make_unique<Probe>(observed);
    };
    registry.add(std::move(probe));
    core::close_system();
    core::set_system_opener([this](std::string_view descriptor) -> const core::Station& {
      catalog = tk::load_descriptor(descriptor, registry);
      station = {.engine = "rig", .catalog = &catalog, .run = {.dt = 0.5, .duration = 1, .real_time = false}};
      return station;
    });
    constexpr std::string_view descriptor = "domain = \"rig\"\nimport = [\"base\"]\n";
    REQUIRE(pb_open(descriptor.data(), descriptor.size()) == PB_OK);
  }
  ~Flow() { core::close_system(); }

  int32_t run() const {
    constexpr std::string_view graph = R"({"nodes":[{"id":"src","type":"probe"},{"id":"one","type":"constant"},
      {"id":"off","type":"probe","commented":true}],"edges":[]})";
    const auto r = pb_run_flow(graph.data(), graph.size(), nullptr, 0, nullptr, 0, nullptr, 0);
    REQUIRE(r > 0);
    return r;
  }
};

}  // namespace

TEST_CASE("pb_run_flow resolves file parameters against the host's flow directory without reading files") {
  Flow flow;
  constexpr std::string_view graph = R"({"flow_dir":"/project/flows","nodes":[
    {"id":"src","type":"probe","params":{"file":"../data/series.pbr"}}],"edges":[]})";
  const auto r = pb_run_flow(graph.data(), graph.size(), nullptr, 0, nullptr, 0, nullptr, 0);
  REQUIRE(r > 0);
  CHECK(flow.file == "/project/data/series.pbr");
  CHECK(pb_run_free(r) == PB_OK);
}

TEST_CASE("pb_run_data owns the rows per flow, including events, and the clock hits their breakpoints") {
  Flow flow;
  const auto a = flow.run(), b = flow.run();
  const auto inf = std::numeric_limits<double>::infinity();
  double times[] = {-0.0, +0.0, 0.125}, values[] = {1, -0.0, 3, 4, inf, std::nan("")};
  REQUIRE(pb_run_data(a, "src!", 3, times, values, 3, 2, PB_TABLE_HOLD) == PB_OK);
  times[0] = 9;
  values[0] = 42;
  REQUIRE(pb_run_data(b, "src", 3, times, values, 1, 2, PB_TABLE_LINEAR) == PB_OK);
  CHECK(pb_run_data(a, "src", 3, times, values, 3, 2, PB_TABLE_LINEAR) == PB_E_ARGUMENT);
  CHECK_THAT(pb_error(), ContainsSubstring("src"));
  double t = -1;
  REQUIRE(pb_run_step(a, nullptr, &t) == PB_OK);
  CHECK(t == 0);
  const auto& seen = flow.observed;
  REQUIRE(seen.times == std::vector<double>{0, 0, 0.125});
  CHECK(std::signbit(seen.times[0]));
  CHECK_FALSE(std::signbit(seen.times[1]));
  CHECK(seen.hold);
  REQUIRE(seen.values.size() == 6);
  CHECK(seen.values[0] == 1);
  CHECK(std::signbit(seen.values[1]));
  CHECK(seen.values[2] == 3);
  CHECK(seen.values[3] == 4);
  CHECK(seen.values[4] == inf);
  CHECK(std::isnan(seen.values[5]));
  CHECK(pb_run_data(a, "src", 3, times, values, 1, 2, PB_TABLE_LINEAR) == PB_E_STATE);
  REQUIRE(pb_run_step(a, nullptr, &t) == PB_OK);
  CHECK(t == 0.125);
  CHECK(pb_run_free(a) == PB_OK);
  CHECK(pb_run_data(a, "src", 3, times, values, 1, 2, PB_TABLE_LINEAR) == PB_E_NOT_FOUND);
  REQUIRE(pb_run_step(b, nullptr, &t) == PB_OK);
  CHECK_FALSE(seen.hold);
  CHECK(seen.times == std::vector<double>{9});
  CHECK(seen.values == std::vector<double>{42, -0.0});
  CHECK(pb_run_free(b) == PB_OK);
}

TEST_CASE("pb_run_data checks the run, node, dimensions, interpolation and time order before replacing data") {
  Flow flow;
  const auto r = flow.run();
  double times[] = {0, 1}, values[] = {1, 2, 3, 4};
  CHECK(pb_run_data(r, "absent", 6, times, values, 2, 2, PB_TABLE_HOLD) == PB_E_NOT_FOUND);
  CHECK_THAT(pb_error(), ContainsSubstring("absent"));
  CHECK(pb_run_data(r, "one", 3, times, values, 2, 2, PB_TABLE_HOLD) == PB_E_ARGUMENT);
  CHECK_THAT(pb_error(), ContainsSubstring("one"));
  CHECK(pb_run_data(r, "off", 3, times, values, 2, 2, PB_TABLE_HOLD) == PB_E_ARGUMENT);
  CHECK(pb_run_data(r, nullptr, 3, times, values, 2, 2, PB_TABLE_HOLD) == PB_E_ARGUMENT);
  CHECK(pb_run_data(r, "src", 3, nullptr, values, 2, 2, PB_TABLE_HOLD) == PB_E_ARGUMENT);
  CHECK(pb_run_data(r, "src", 3, times, nullptr, 2, 2, PB_TABLE_HOLD) == PB_E_ARGUMENT);
  CHECK(pb_run_data(r, "src", 3, times, values, 0, 2, PB_TABLE_HOLD) == PB_E_ARGUMENT);
  CHECK(pb_run_data(r, "src", 3, times, values, 2, 0, PB_TABLE_HOLD) == PB_E_ARGUMENT);
  CHECK(pb_run_data(r, "src", 3, times, values, 2, 1, PB_TABLE_HOLD) == PB_E_ARGUMENT);
  CHECK_THAT(pb_error(), ContainsSubstring("src"));
  CHECK(pb_run_data(r, "src", 3, times, values, UINT32_MAX, UINT32_MAX, PB_TABLE_HOLD) == PB_E_ARGUMENT);
  CHECK(pb_run_data(r, "src", 3, times, values, 2, 2, 2) == PB_E_ARGUMENT);
  CHECK(pb_run_data(r, "src", 3, times, values, 2, 2, -1) == PB_E_ARGUMENT);
  times[1] = std::nan("");
  CHECK(pb_run_data(r, "src", 3, times, values, 2, 2, PB_TABLE_HOLD) == PB_E_ARGUMENT);
  CHECK(pb_run_data(r, "src", 3, times + 1, values, 1, 2, PB_TABLE_HOLD) == PB_E_ARGUMENT);
  times[1] = std::numeric_limits<double>::infinity();
  REQUIRE(pb_run_data(r, "src", 3, times, values, 2, 2, PB_TABLE_HOLD) == PB_OK);
  REQUIRE(pb_run_data(r, "src", 3, times, values + 2, 1, 2, PB_TABLE_LINEAR) == PB_OK);
  REQUIRE(pb_run_step(r, nullptr, nullptr) == PB_OK);
  CHECK(flow.observed.values == std::vector<double>{3, 4});
  CHECK_FALSE(flow.observed.hold);
  CHECK(pb_run_free(r) == PB_OK);

  constexpr std::string_view bad = R"({"nodes":[{"id":"bad","type":"unknown"}],"edges":[]})";
  const auto failed = pb_run_flow(bad.data(), bad.size(), nullptr, 0, nullptr, 0, nullptr, 0);
  REQUIRE(failed > 0);
  CHECK(pb_run_data(failed, "bad", 3, times, values, 1, 2, PB_TABLE_LINEAR) == PB_E_FAILED);
  CHECK_THAT(pb_error(), ContainsSubstring("bad"));
  CHECK(pb_run_free(failed) == PB_OK);

  const auto system = pb_system_new("spring", 6, nullptr, 0);
  REQUIRE(system > 0);
  const auto sys_run = pb_run_system(system, nullptr, 0);
  REQUIRE(sys_run > 0);
  CHECK(pb_run_data(sys_run, "src", 3, times, values, 2, 2, PB_TABLE_LINEAR) == PB_E_ARGUMENT);
  CHECK(pb_run_free(sys_run) == PB_OK);
  CHECK(pb_system_free(system) == PB_OK);
}
