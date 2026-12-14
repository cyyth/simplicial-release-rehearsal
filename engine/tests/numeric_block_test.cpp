// NumericBlock (#258, E1): a block of numbers on spans, run by the engine with no map per call, and its Values forms
// as adapters (an analysis, lanes, a Step flow) by the ports its instance has.
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <span>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "paperboat/core/run.hpp"
#include "paperboat/core/sample.hpp"
#include "rig.hpp"

namespace core = paperboat::core;
namespace tk = paperboat::toolkit;
using core::json;

namespace {

// y = a − 2·b, and wired = 1 when b is wired (an unwired input reads 0)
struct Mix final : tk::NumericBlock {
  void step_into(const tk::Context&, tk::Ports ports) override {
    ports.out[0] = ports.in[0] - 2 * ports.in[1];
    ports.out[1] = ports.wired(1) ? 1 : 0;
  }
  bool stateless() const override { return true; }
};

// A running total of u, without feedthrough: y is the total before this step's u.
struct Total final : tk::NumericBlock {
  void step_into(const tk::Context&, tk::Ports ports) override { total += ports.in[0]; }
  void outputs_into(std::span<double> out) const override { out[0] = total; }
  bool feedthrough() const override { return false; }
  double total = 0;
};

// y = u, with one zero crossing (u − 100, never reached here) that counts how often the run evaluates it
struct Watch final : tk::NumericBlock {
  void step_into(const tk::Context&, tk::Ports ports) override { ports.out[0] = ports.in[0]; }
  bool stateless() const override { return true; }
  std::size_t zero_crossing_count() const override { return 1; }
  void zero_crossings_into(const tk::Context&, std::span<const double> in, std::span<double> g) const override {
    ++evaluated;
    g[0] = in[0] - 100;
  }
  static inline std::size_t evaluated = 0;
};

// y = u, keeping the times it was evaluated at the solver's minor steps
struct Tally final : tk::NumericBlock {
  void step_into(const tk::Context& ctx, tk::Ports ports) override {
    if (ctx.minor) at.push_back(ctx.t);
    ports.out[0] = ports.in[0];
  }
  bool stateless() const override { return true; }
  static inline std::vector<double> at;
};

// y = u until t reaches 1, then it throws: a block that fails in the pass
struct Brittle final : tk::NumericBlock {
  void step_into(const tk::Context& ctx, tk::Ports ports) override {
    if (ctx.t >= 1) throw std::runtime_error("brittle");
    ports.out[0] = ports.in[0];
  }
  bool stateless() const override { return true; }
};

// x' = −x from 1, y = x; its derivatives throw from t = 1.5: a block that fails at the solver's minor steps
struct Leaky final : tk::NumericBlock {
  void step_into(const tk::Context&, tk::Ports) override {}
  void outputs_into(std::span<double> out) const override { out[0] = x; }
  bool feedthrough() const override { return false; }
  std::size_t states() const override { return 1; }
  std::vector<double> state() const override { return {x}; }
  void set_state(const std::vector<double>& s) override { x = s[0]; }
  void derivatives_into(const tk::Context& ctx, std::span<const double>, std::span<double> dx) const override {
    if (ctx.t >= 1.5) throw std::runtime_error("leaky");
    dx[0] = -x;
  }
  double x = 1;
};

// x' = 0 from 1, y = x; from t = 1 its state has two numbers for the one it says it has
struct Grower final : tk::NumericBlock {
  void step_into(const tk::Context& ctx, tk::Ports) override { grown = ctx.t >= 1; }
  void outputs_into(std::span<double> out) const override { out[0] = x; }
  bool feedthrough() const override { return false; }
  std::size_t states() const override { return 1; }
  std::vector<double> state() const override { return grown ? std::vector{x, x} : std::vector{x}; }
  void set_state(const std::vector<double>& s) override { x = s[0]; }
  void derivatives_into(const tk::Context&, std::span<const double>, std::span<double> dx) const override { dx[0] = 0; }
  double x = 1;
  bool grown = false;
};

// y = 5, at a rate of its own: every 4 s from t = 2 (its params sample_time and sample_offset)
struct Late final : tk::NumericBlock {
  void step_into(const tk::Context&, tk::Ports ports) override { ports.out[0] = 5; }
  bool stateless() const override { return true; }
};

const tk::Catalog& catalog() {
  static const tk::Registry registry = [] {
    tk::Registry r = rig::registry();
    r.add(tk::define_block<Mix>(
        "rig", {.type = "mix", .label = "Mix", .inputs = {{"a"}, {"b"}}, .outputs = {{"y"}, {"wired"}}}));
    r.add(tk::define_block<Total>(
        "rig", {.type = "total", .label = "Total", .inputs = {{"u"}}, .outputs = {{"y"}}, .feedthrough = false}));
    r.add(tk::define_block<Tally>("rig", {.type = "tally", .label = "Tally", .inputs = {{"u"}}, .outputs = {{"y"}}}));
    r.add(tk::define_block<Watch>("rig", {.type = "watch", .label = "Watch", .inputs = {{"u"}}, .outputs = {{"y"}}}));
    r.add(tk::define_block<Late>(
        "rig", {.type = "late",
                .label = "Late",
                .outputs = {{"y"}},
                .params = {{.id = "sample_time", .default_value = 4}, {.id = "sample_offset", .default_value = 2}}}));
    r.add(tk::define_block<Brittle>("rig",
                                    {.type = "brittle", .label = "Brittle", .inputs = {{"u"}}, .outputs = {{"y"}}}));
    r.add(tk::define_block<Grower>(
        "rig", {.type = "grower", .label = "Grower", .inputs = {{"u"}}, .outputs = {{"y"}}, .feedthrough = false}));
    r.add(tk::define_block<Leaky>(
        "rig", {.type = "leaky", .label = "Leaky", .inputs = {{"u"}}, .outputs = {{"y"}}, .feedthrough = false}));
    return r;
  }();
  static const tk::Catalog c =
      tk::load_descriptor("domain = \"rig\"\nimport = [\"base\", \"math\", \"signal\", \"board\"]\n", registry);
  return c;
}

const tk::CatalogEntry& entry(const std::string& type) {
  for (const auto& e : catalog().entries)
    if (e.def.type == type) return e;
  throw std::logic_error("no " + type);
}

// What `shown` samples over the run, (t, v), on the solver `settings` names
std::vector<std::pair<double, double>> run_samples(const json& graph, const std::string& shown, double dt,
                                                   double duration, const json& settings) {
  const core::Station station{
      .engine = "test", .catalog = &catalog(), .run = {.dt = dt, .duration = duration, .real_time = false}};
  std::vector<std::pair<double, double>> seen;
  const auto status = core::run(
      "r", graph, nullptr, station, [](const json&) {}, nullptr, {}, settings, nullptr, nullptr, nullptr, nullptr,
      [&](std::span<const core::Sample> samples) {
        for (const auto& s : samples)
          if (s.node == shown) seen.emplace_back(s.t, std::get<double>(s.v));
      });
  REQUIRE(status == "done");
  return seen;
}

std::vector<double> run_graph(const json& graph, const std::string& shown) {
  std::vector<double> seen;
  for (const auto& [t, v] : run_samples(graph, shown, 1, 3, nullptr)) seen.push_back(v);
  return seen;
}

json node(const std::string& id, const std::string& type, json params = json::object()) {
  return {{"id", id}, {"type", type}, {"params", std::move(params)}};
}
json wire(const std::string& from, const std::string& out, const std::string& to, const std::string& in) {
  return {{"from", {from, out}}, {"to", {to, in}}};
}

}  // namespace

TEST_CASE("a numeric block runs on numbers in port order, an unwired input 0") {
  const json graph = {
      {"nodes", {node("c", "constant", {{"value", 5}}), node("m", "mix"), node("g", "graph"), node("w", "graph")}},
      {"edges", {wire("c", "y", "m", "a"), wire("m", "y", "g", "in"), wire("m", "wired", "w", "in")}}};
  CHECK(run_graph(graph, "g") == std::vector<double>{5, 5, 5, 5});
  CHECK(run_graph(graph, "w") == std::vector<double>{0, 0, 0, 0});
}

TEST_CASE("an input whose source hasn't given its outputs yet is unwired, read from the run's slots or as Values") {
  // Late runs at its own hits, from t = 2 (#126): before, its output is absent, so Mix's b reads 0 and is not wired;
  // from its first hit on, it is (#258, E1b: the slots keep this). Mix runs at every clock step (its a comes from
  // Total, on the clock). A graph on Late reads 0 before, 5 after.
  const json graph = {{"nodes",
                       {node("one", "constant", {{"value", 1}}), node("total", "total"), node("late", "late"),
                        node("m", "mix"), node("g", "graph"), node("h", "graph")}},
                      {"edges",
                       {wire("one", "y", "total", "u"), wire("total", "y", "m", "a"), wire("late", "y", "m", "b"),
                        wire("m", "wired", "g", "in"), wire("late", "y", "h", "in")}}};
  std::vector<double> wired, late;
  for (const auto& [t, v] : run_samples(graph, "g", 1, 4, nullptr)) wired.push_back(v);
  for (const auto& [t, v] : run_samples(graph, "h", 1, 4, nullptr)) late.push_back(v);
  CHECK(wired == std::vector<double>{0, 0, 1, 1, 1});
  CHECK(late == std::vector<double>{0, 0, 5, 5, 5});
}

TEST_CASE("a numeric block without feedthrough gives its outputs before its inputs, and takes them after") {
  const json graph = {{"nodes", {node("c", "constant", {{"value", 2}}), node("t", "total"), node("g", "graph")}},
                      {"edges", {wire("c", "y", "t", "u"), wire("t", "y", "g", "in")}}};
  CHECK(run_graph(graph, "g") == std::vector<double>{0, 2, 4, 6});
}

TEST_CASE("a numeric block's Values forms are adapters, by the ports its instance has") {
  const tk::Context ctx;
  auto mix = entry("mix").make({}, {});
  const auto numbers = [](const tk::Values& v) {
    std::vector<std::pair<std::string, double>> out;
    for (const auto& [k, x] : v) out.emplace_back(k, std::get<double>(x));
    return out;
  };
  using Numbers = std::vector<std::pair<std::string, double>>;
  CHECK(numbers(mix->step(ctx, {{"a", 7.0}, {"b", 1.0}})) == Numbers{{"wired", 1}, {"y", 5}});
  CHECK(numbers(mix->step(ctx, {{"a", 7.0}})) == Numbers{{"wired", 0}, {"y", 7}});  // b absent: 0, not wired
  CHECK(numbers(mix->step(ctx, {{"a", 7.0}, {"b", std::string("x")}})) ==
        Numbers{{"wired", 1}, {"y", 7}});  // not a number: 0
  // A Sum's ports are as its signs make them: a, b, c for "+-+".
  auto sum = entry("sum").make({}, {{"signs", "+-+"}});
  CHECK(numbers(sum->step(ctx, {{"a", 1.0}, {"b", 2.0}, {"c", 4.0}})) == Numbers{{"y", 3}});
  // A total without feedthrough: outputs() from its state, step() taking its input.
  auto total = entry("total").make({}, {});
  total->step(ctx, {{"u", 3.0}});
  CHECK(numbers(total->outputs()) == Numbers{{"y", 3}});
}

TEST_CASE("a numeric block called by Values before its ports are set says so") {
  Mix mix;
  CHECK_THROWS_AS(mix.step(tk::Context{}, {{"a", 1.0}}), std::logic_error);
}

TEST_CASE("a step's end gives the event functions for the next step's start: evaluated once per step (#258)") {
  // 1 → Integrator → Watch, its crossing never reached: on rk4, 8 steps of 0.125 s (whole in binary, so a step's
  // end is the next one's start bit for bit) evaluate it at the first start and at each step's end, not again at
  // each start. With the Watch's output read at the solver's stages (into a second
  // Integrator) too: what it is of is read right after the pass, before the stages move it.
  for (const bool staged : {false, true}) {
    INFO("read at the stages: " << staged);
    json edges = {wire("one", "y", "x", "u"), wire("x", "y", "w", "u"), wire("w", "y", "g", "in")};
    if (staged) edges.push_back(wire("w", "y", "acc", "u"));
    const json graph = {{"nodes",
                         {node("one", "constant", {{"value", 1}}), node("x", "integrator"), node("w", "watch"),
                          node("acc", "integrator"), node("g", "graph")}},
                        {"edges", edges}};
    Watch::evaluated = 0;
    const auto seen = run_samples(graph, "g", 0.125, 1, {{"solver", "rk4"}});
    REQUIRE(seen.size() == 9);
    CHECK(Watch::evaluated == 9);  // at t = 0, then at each step's end; twice a step before
  }
}

TEST_CASE("on rk45 a step's end takes the last stage's outputs for its event functions (#258, E1b)") {
  // 1 → Integrator → Tally → Integrator, the Tally read at the solver's stages, and Tally → Watch, a crossing never
  // reached. rk45's last stage is at its step's end, at the state it returns: the event functions there take the
  // Tally's outputs as that stage left them. So at a step's end it is evaluated three times at the minor steps (rk45's
  // sixth and seventh stages, both there, then the next step's first), not four. The first step's end is evaluated
  // four times: the functions at its start (t = 0, not given by a step before) are evaluated after the solver's step.
  const json graph = {{"nodes",
                       {node("one", "constant", {{"value", 1}}), node("x", "integrator"), node("c", "tally"),
                        node("acc", "integrator"), node("w", "watch"), node("g", "graph")}},
                      {"edges",
                       {wire("one", "y", "x", "u"), wire("x", "y", "c", "u"), wire("c", "y", "acc", "u"),
                        wire("c", "y", "w", "u"), wire("w", "y", "g", "in")}}};
  Tally::at.clear();
  const auto seen = run_samples(graph, "g", 0.125, 1, {{"solver", "rk45"}, {"solver_options", {{"max_step", 0.125}}}});
  REQUIRE(seen.size() == 9);
  for (std::size_t i = 1; i + 1 < seen.size(); ++i) {
    const double end = seen[i].first;
    INFO("the step's end " << end);
    CHECK(std::ranges::count(Tally::at, end) == (i == 1 ? 4 : 3));
  }
}

TEST_CASE("a step's end stands for the next start only when the pass left the functions' inputs as they were (#258)") {
  // x = 1.125 − t (an Integrator of −1) through |x| (Hypot) plus a Step to −0.25 at t = 1, into a Saturation whose
  // min is −0.0625 and whose output an Integrator reads (so the chain is evaluated at the solver's stages); rk4 at
  // dt 0.5. At t = 1 the Step drops u from 0.125 to −0.125, under the min, and u rises back over it at t = 1.3125.
  // The step from t = 1 must start from u = −0.125: rk4's last stage (x = −0.375, |x| − 0.25 = 0.125) gives back the
  // last end's u exactly, so the functions' inputs are read right after the pass, not after the solver's stages.
  const json graph = {
      {"nodes",
       {node("minus", "constant", {{"value", -1}}), node("x", "integrator", {{"initial", 1.125}}), node("abs", "hypot"),
        node("drop", "step", {{"at", 1}, {"value", -0.25}}), node("u", "sum"),
        node("sat", "saturation", {{"min", -0.0625}, {"max", 10}}), node("acc", "integrator"), node("g", "graph")}},
      {"edges",
       {wire("minus", "y", "x", "u"), wire("x", "y", "abs", "a"), wire("abs", "y", "u", "a"),
        wire("drop", "y", "u", "b"), wire("u", "y", "sat", "u"), wire("sat", "y", "acc", "u"),
        wire("sat", "y", "g", "in")}}};
  const auto seen = run_samples(graph, "g", 0.5, 2, {{"solver", "rk4"}});
  CHECK(
      std::ranges::any_of(seen, [](const auto& s) { return std::abs(s.first - 1.3125) < 1e-9; }));  // a step ends there
}

TEST_CASE("a clock run names the block that throws, in the pass or at the solver's minor steps (#258)") {
  // The pass and the solver's evaluations name the block they call without a guard per call: one that throws leaves
  // its name for the run's end, which reports it as the block at fault.
  const core::Station station{
      .engine = "test", .catalog = &catalog(), .run = {.dt = 0.25, .duration = 3, .real_time = false}};
  const auto failed = [&](const json& graph) {
    std::vector<json> out;
    const auto status = core::run("r", graph, nullptr, station, [&](const json& m) { out.push_back(m); }, nullptr, {},
                                  {{"solver", "rk4"}});
    CHECK(status == "failed");
    std::string node, text;
    for (const auto& m : out) {
      if (m["type"] == "node.state" && m["state"] == "failed") node = m["node"];
      if (m["type"] == "log" && m["level"] == "error") text = m["text"];
    }
    return std::pair{node, text};
  };
  const json pass = {{"nodes", {node("one", "constant", {{"value", 1}}), node("b", "brittle"), node("g", "graph")}},
                     {"edges", {wire("one", "y", "b", "u"), wire("b", "y", "g", "in")}}};
  const auto [in_pass, said] = failed(pass);
  CHECK(in_pass == "b");
  CHECK(said == "b: brittle");
  const json minor = {{"nodes", {node("k", "leaky"), node("one", "constant", {{"value", 1}}), node("g", "graph")}},
                      {"edges", {wire("one", "y", "k", "u"), wire("k", "y", "g", "in")}}};
  const auto [at_minor, why] = failed(minor);
  CHECK(at_minor == "k");
  CHECK(why == "k: leaky");
  // a state the solver takes of another size than the block said: the run ends there, naming it, not a step
  // integrated over a state out of place
  const json grows = {{"nodes", {node("k", "grower"), node("one", "constant", {{"value", 1}}), node("g", "graph")}},
                      {"edges", {wire("one", "y", "k", "u"), wire("k", "y", "g", "in")}}};
  const auto [grew, what] = failed(grows);
  CHECK(grew == "k");
  CHECK(what == "k: gave 2 states for 1");
}
