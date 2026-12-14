// continuous/integrator: y' = u, as Simulink's Integrator: an initial value, optional limits, and a reset input.

#include <algorithm>
#include <cmath>
#include <limits>
#include <optional>
#include <memory>
#include <string>
#include <utility>

#include "common.hpp"
#include "continuous/compact.hpp"
#include "paperboat/toolkit/solve.hpp"

namespace paperboat::toolkit::continuous {
namespace {

// No direct feedthrough: it outputs its state (outputs()), then takes the step's input after the pass
// (step()), so a loop through it is not an algebraic loop.
class Integrator : public NumericBlock {  // inputs u, reset; output y
 public:
  Integrator(double initial, std::string solver, bool limit, double lower, double upper)
      : initial_(initial),
        lower_(limit ? std::min(lower, upper) : -std::numeric_limits<double>::infinity()),
        upper_(limit ? std::max(lower, upper) : std::numeric_limits<double>::infinity()),
        y_(std::clamp(initial, lower_, upper_)),
        solver_name_(std::move(solver)),
        solver_(solve::make(solver_name_)) {}
  void outputs_into(std::span<double> out) const override { out[0] = y_; }
  std::optional<LinearModel> linearize(const Values&) const override {
    return LinearModel{.inputs = {"u"}, .outputs = {"y"}, .states = 1, .A = {0}, .B = {1}, .C = {1}, .D = {0}};
  }
  // Continuous form (#108): on the run's solver, the run integrates y with the Models, evaluating u at its
  // minor steps; step() then takes the reset and holds y within its limits.
  std::size_t states() const override { return solver_name_ == "auto" || solver_name_.empty() ? 1 : 0; }
  std::vector<double> state() const override { return {y_}; }
  void set_state(const std::vector<double>& x) override { y_ = std::clamp(x.at(0), lower_, upper_); }
  void state_into(std::span<double> x) const override { x[0] = y_; }
  void set_state_from(std::span<const double> x) override { y_ = std::clamp(x[0], lower_, upper_); }
  void derivatives_into(const Context&, std::span<const double> in, std::span<double> dx) const override {
    dx[0] = rate(in[0]);
  }
  void integrated() override { integrated_ = true; }
  // its reset (the run ends a step where it rises, so it lands there, #156 review) and its limits, when it has
  // them (a step ends where it reaches one, #114)
  std::size_t zero_crossing_count() const override { return std::isfinite(upper_) ? 3 : 1; }
  void zero_crossings_into(const Context&, std::span<const double> in, std::span<double> g) const override {
    g[0] = in[1] > 0 ? 1.0 : -1.0;
    if (!std::isfinite(upper_)) return;
    g[1] = y_ - upper_;
    g[2] = y_ - lower_;
  }

  void step_into(const Context& ctx, Ports ports) override {
    // a reset's rising edge: back to the initial value (the run then starts its solver afresh)
    const bool high = ports.in[1] > 0;
    const bool reset = high && !was_high_;
    was_high_ = high;
    if (reset) {
      ports.out[0] = y_ = std::clamp(initial_, lower_, upper_);  // gives its outputs too, as it always has
      return;
    }
    if (integrated_) {
      ports.out[0] = y_;
      return;
    }
    const double u = ports.in[0];
    solve::State s = {y_};
    solver_->step(s, ctx.t, ctx.dt, [&](double, const solve::State& x) {
      const double saved = y_;
      y_ = std::clamp(x[0], lower_, upper_);
      const double r = rate(u);
      y_ = saved;
      return solve::State{r};
    });
    ports.out[0] = y_ = std::clamp(s[0], lower_, upper_);
  }

 private:
  // y' = u, but none past a limit it is at (Simulink's limited integrator holds there)
  double rate(double u) const { return (y_ >= upper_ && u > 0) || (y_ <= lower_ && u < 0) ? 0.0 : u; }
  double initial_, lower_, upper_, y_;
  std::string solver_name_;
  std::unique_ptr<solve::Solver> solver_;
  bool integrated_ = false;  // the run integrates y (integrated())
  bool was_high_ = false;
};

}  // namespace

void add_integrator(Registry& registry) {
  auto t = make_template(
      "continuous", "integrator", "Integrator", {"u", "reset"}, {"y"},
      {{.id = "initial", .default_value = 0.0},
       solve::param(),
       {.id = "limit", .default_value = 0, .type = "boolean"},
       {.id = "lower", .default_value = -1.0},
       {.id = "upper", .default_value = 1.0}},
      [](const Values& p, const Config&) {
        return std::make_unique<Integrator>(get_or(p, "initial"), get_text(p, "solver", "auto"),
                                            get_or(p, "limit") != 0, get_or(p, "lower", -1.0), get_or(p, "upper", 1.0));
      },
      "Accumulates its input over time: y' = u from its initial value. Limit holds it between lower and upper; "
      "a rising reset puts it back to its initial value. A feedback loop may pass through it.");
  t.def.feedthrough = false;
  t.def.elementwise = true;
  apply_compact_view(t);
  registry.add(std::move(t));
}

}  // namespace paperboat::toolkit::continuous
