// The continuous and discrete blocks that moved here from the control toolkit (#126): their tests came with
// them, run on the blocks by themselves (stepped directly, each on its own solver), as the toolkit ran them.

#include <algorithm>
#include <cmath>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include "paperboat/toolkit/registry.hpp"
#include "paperboat/toolkit/solve.hpp"

using namespace paperboat::toolkit;
using Catch::Matchers::WithinAbs;

namespace {

std::unique_ptr<Block> make(const std::string& name, const Values& params) {
  const Template* t = builtins().find(name);
  REQUIRE(t != nullptr);
  return t->make(params, t->config);
}

double out(Block& block, double t, const Values& in = {}, const std::string& port = "y", double dt = 0.01) {
  return get_or(block.step(Context{.t = t, .dt = dt}, in), port);
}

// The block's `port` for the inputs u(t, k) at steps of dt.
template <class U>
std::vector<double> run(Block& block, int steps, double dt, U u, const std::string& port = "y") {
  std::vector<double> ys;
  for (int k = 0; k < steps; ++k) ys.push_back(get_or(block.step(Context{.t = k * dt, .dt = dt}, u(k * dt, k)), port));
  return ys;
}

Values u_is(double v) { return {{"u", v}}; }

void check_series(const std::vector<double>& got, const std::vector<double>& want, double tol = 1e-12) {
  REQUIRE(got.size() == want.size());
  for (std::size_t i = 0; i < want.size(); ++i) CHECK_THAT(got[i], WithinAbs(want[i], tol));
}

template <class Fn>
std::string error_of(Fn fn) {
  try {
    fn();
  } catch (const std::invalid_argument& error) {
    return error.what();
  }
  return {};
}

// A PI loop on an integrator plant x' = u, the output limited to ±1, chasing r = 10 for 20 s,
// then r = 0. Returns x's peak after r drops: wind-up makes it overshoot far below 0. `sign` -1: a
// reverse-acting loop (x' = −u, negative gains), the same response.
double windup_undershoot(const std::string& anti_windup, double sign = 1) {
  auto pid = make("continuous/pid",
                  {{"kp", sign}, {"ki", sign}, {"u_min", -1.0}, {"u_max", 1.0}, {"anti_windup", anti_windup}});
  const double dt = 0.01;
  double x = 0, low = 0;
  for (int k = 0; k < 6000; ++k) {
    const double t = k * dt, r = t < 20 ? 10.0 : 0.0;
    const double u = get_or(pid->step(Context{.t = t, .dt = dt}, {{"e", r - x}}), "u");
    x += sign * u * dt;
    if (t > 20) low = std::min(low, x);
  }
  return low;
}

}  // namespace

TEST_CASE("PID limits its output and keeps its integral from winding up") {
  auto limited = make("continuous/pid", {{"kp", 10.0}, {"u_min", -2.0}, {"u_max", 2.0}});
  CHECK(get_or(limited->step(Context{.t = 0, .dt = 0.1}, {{"e", 1.0}}), "u") == 2.0);
  CHECK(windup_undershoot("none") < -5.0);
  CHECK(windup_undershoot("clamp") > -1.0);
  CHECK(windup_undershoot("back_calc") > -1.0);
  CHECK(windup_undershoot("none", -1) < -5.0);
  CHECK(windup_undershoot("clamp", -1) > -1.0);  // ki < 0: it stops integrating when ki·e drives u further in
}

TEST_CASE("PID n filters the derivative") {
  // kd s / (s / n + 1) on a unit step in e: the kick decays with time constant 1/n.
  auto pid = make("continuous/pid", {{"kp", 0.0}, {"kd", 1.0}, {"n", 10.0}});
  const auto us = run(*pid, 40, 0.01, [](double, int k) { return Values{{"e", k == 0 ? 0.0 : 1.0}}; }, "u");
  CHECK(us[1] < 10.0);                                       // unfiltered it would be 1 / dt = 100
  CHECK_THAT(us[1], WithinAbs(1.0 / (0.1 + 0.01), 1e-12));  // backward Euler: kd / (1/n + dt)
  CHECK(us.back() < 0.1 * us[1]);                            // decays
  CHECK_THROWS(make("continuous/pid", {{"n", -1.0}}));
}

TEST_CASE("Transfer function in z runs direct form II transposed") {
  // H(z) = 1/(z - 0.5): y[0] = 0, y[1] = 1, y[2] = 1.5, ...
  auto transfer = make("continuous/transfer_fn", {{"num", "1"}, {"den", "1 -0.5"}, {"domain", "z"}});
  CHECK_THAT(out(*transfer, 0.0, {{"u", 1.0}}), WithinAbs(0.0, 1e-12));
  CHECK_THAT(out(*transfer, 1.0, {{"u", 1.0}}), WithinAbs(1.0, 1e-12));
  CHECK_THAT(out(*transfer, 2.0, {{"u", 1.0}}), WithinAbs(1.5, 1e-12));
  CHECK_THAT(out(*transfer, 3.0, {{"u", 1.0}}), WithinAbs(1.75, 1e-12));
}

TEST_CASE("State space in z updates x[k+1] = A x[k] + B u[k]") {
  auto model = make("continuous/state_space", {{"A", "1"}, {"B", "1"}, {"C", "1"}, {"D", "0"}, {"domain", "z"}});
  for (int k = 0; k < 4; ++k) {
    const Values values = model->step(Context{.t = 0.0, .dt = 1.0}, {{"u", Vector{1.0}}});
    const Vector* y = get_vector(values, "y");
    const Vector* x = get_vector(values, "x");
    REQUIRE(y != nullptr);
    REQUIRE(x != nullptr);
    CHECK_THAT((*y)[0], WithinAbs(k, 1e-12));
    CHECK_THAT((*x)[0], WithinAbs(k, 1e-12));
  }
}

TEST_CASE("State space takes a 2x2 model and a zero D") {
  auto model = make(
      "continuous/state_space",
      {{"A", "[[0, 1], [0, 0]]"}, {"B", "[[0], [1]]"}, {"C", "1 0"}, {"D", "0"}, {"domain", "s"}, {"solver", "rk4"}});
  const Values values = model->step(Context{.t = 0.0, .dt = 0.1}, {{"u", Vector{1.0}}});
  const Vector* y = get_vector(values, "y");
  const Vector* x = get_vector(values, "x");
  REQUIRE(y != nullptr);
  REQUIRE(x != nullptr);
  REQUIRE(y->size() == 1);
  REQUIRE(x->size() == 2);
  CHECK_THAT((*x)[0], WithinAbs(0.005, 1e-9));
  CHECK_THAT((*x)[1], WithinAbs(0.1, 1e-9));
  CHECK_THAT((*y)[0], WithinAbs(0.005, 1e-9));
}

TEST_CASE("State space starts from x0") {
  // Mass-spring-damper free decay from x0 = [1; 0]: x1' = x2, x2' = -4 x1 - 0.6 x2, against its closed form
  auto ss = make("continuous/state_space", {{"A", "0 1; -4 -0.6"},
                                            {"B", "0; 1"},
                                            {"C", "1 0"},
                                            {"D", "0"},
                                            {"x0", "1; 0"},
                                            {"domain", "s"},
                                            {"solver", "rk4"}});
  const double dt = 0.02;
  Values last;
  for (int k = 0; k < 50; ++k) last = ss->step(Context{.t = k * dt, .dt = dt}, {});
  const Vector* x = get_vector(last, "x");
  REQUIRE(x != nullptr);
  REQUIRE(x->size() == 2);
  // x1 = e^(−0.3 t) (cos ωt + 0.3/ω sin ωt), ω = √(4 − 0.09), at t = 1
  const double w = std::sqrt(4 - 0.09);
  CHECK_THAT((*x)[0], WithinAbs(std::exp(-0.3) * (std::cos(w) + 0.3 / w * std::sin(w)), 1e-6));
  CHECK_THROWS(make("continuous/state_space", {{"A", "1 0; 0 1"}, {"B", "1; 0"}, {"C", "1 0"}, {"x0", "1 2 3"}}));
}

TEST_CASE("Zero-pole-gain builds k (s - z) / (s - p) from real and complex roots, and refuses an unpaired one") {
  const auto unit_step = [](double, int) { return u_is(1.0); };
  auto real = make("continuous/zpk", {{"poles", "-1 -2"}, {"gain", 2.0}, {"solver", "rk4"}});
  CHECK_THAT(run(*real, 3000, 0.01, unit_step).back(), WithinAbs(1.0, 1e-6));
  auto pair = make("continuous/zpk", {{"poles", "[-1+2j, -1-2j]"}, {"gain", 5.0}, {"solver", "rk4"}});
  CHECK_THAT(run(*pair, 3000, 0.01, unit_step).back(), WithinAbs(1.0, 1e-6));
  CHECK_THROWS(make("continuous/zpk", {{"poles", "-1+2j"}}));
  CHECK_THROWS(make("continuous/zpk", {{"poles", "-1+x"}}));
}

TEST_CASE("Derivative follows a ramp's slope, and refuses tau 0") {
  auto d = make("continuous/derivative", {{"tau", 0.01}});
  CHECK_THAT(run(*d, 1000, 0.001, [](double t, int) { return u_is(3.0 * t); }).back(), WithinAbs(3.0, 1e-6));
  CHECK_THROWS(make("continuous/derivative", {{"tau", 0.0}}));
}

TEST_CASE("Discrete integrator: methods, limits and reset") {
  auto fwd = make("discrete/discrete_integrator", {{"method", "forward"}});
  check_series(run(*fwd, 3, 0.5, [](double, int) { return u_is(2.0); }), {0, 1, 2});
  auto back = make("discrete/discrete_integrator", {{"method", "backward"}});
  check_series(run(*back, 3, 0.5, [](double, int) { return u_is(2.0); }), {1, 2, 3});
  auto trap = make("discrete/discrete_integrator", {{"method", "trapezoid"}});
  check_series(run(*trap, 3, 1.0, [](double, int k) { return u_is(k); }), {0, 0.5, 2});
  auto held = make("discrete/discrete_integrator", {{"method", "backward"}, {"upper", 1.5}, {"lower", -1.0}});
  check_series(run(*held, 4, 0.5, [](double, int k) { return Values{{"u", 2.0}, {"reset", k == 3 ? 1.0 : 0.0}}; }),
               {1, 1.5, 1.5, 0});
}

TEST_CASE("Transfer function and state space name the parameter their bad text is in") {
  CHECK(error_of([] { make("continuous/transfer_fn", {{"num", "1 x 2"}}); }).find("num") != std::string::npos);
  CHECK(error_of([] { make("continuous/transfer_fn", {{"den", "[1, 2"}}); }).find("den") != std::string::npos);
  CHECK(error_of([] { make("continuous/transfer_fn", {{"den", "1 2; 3 4"}}); }).find("den") != std::string::npos);
  CHECK(error_of([] { make("continuous/transfer_fn", {{"den", "0 1"}}); }).find("den") != std::string::npos);
  CHECK(error_of([] { make("continuous/transfer_fn", {{"num", "1 0 0"}, {"den", "1 1"}}); }).find("num") !=
        std::string::npos);
  CHECK(error_of([] { make("continuous/state_space", {{"A", "1 0; 0 1"}, {"B", "1 2"}, {"C", "1 0"}}); }).find("B") !=
        std::string::npos);
  CHECK(error_of([] {
          make("continuous/state_space", {{"A", "1 0; 0 1"}, {"B", "1; 0"}, {"C", "1 2 3"}});
        }).find("C") != std::string::npos);
  CHECK(error_of([] {
          make("continuous/state_space", {{"A", "1 0; 0 1"}, {"B", "1; 0"}, {"C", "1 0"}, {"D", "1 2"}});
        }).find("D") != std::string::npos);
  CHECK(error_of([] { make("continuous/state_space", {{"A", "1 2 3; 4 5 6"}, {"B", "1"}, {"C", "1"}}); }).find("A") !=
        std::string::npos);
}

TEST_CASE("PID: proportional, integral e·dt, a derivative that starts at zero, and instances apart") {
  const double dt = 0.1;
  auto u = [&](Block& b, double t, double e) { return out(b, t, {{"e", e}}, "u", dt); };
  SECTION("proportional only") {
    auto p = make("continuous/pid", {{"kp", 4}, {"ki", 0}, {"kd", 0}});
    CHECK(u(*p, 0, 0.5) == 2.0);
  }
  SECTION("integral accumulates e·dt") {
    auto i = make("continuous/pid", {{"kp", 0}, {"ki", 1}, {"kd", 0}});
    u(*i, 0.0, 1);
    u(*i, 0.1, 1);
    CHECK_THAT(u(*i, 0.2, 1), WithinAbs(0.3, 1e-12));
  }
  SECTION("derivative is zero on the first step, then a backward difference") {
    auto d = make("continuous/pid", {{"kp", 0}, {"ki", 0}, {"kd", 1}});
    CHECK(u(*d, 0.0, 1) == 0.0);
    CHECK_THAT(u(*d, 0.1, 1.5), WithinAbs(5.0, 1e-12));
  }
  SECTION("instances don't share state") {
    auto a = make("continuous/pid", {{"kp", 0}, {"ki", 1}, {"kd", 0}});
    auto b = make("continuous/pid", {{"kp", 0}, {"ki", 1}, {"kd", 0}});
    u(*a, 0, 10);
    CHECK_THAT(u(*b, 0, 1), WithinAbs(0.1, 1e-12));
  }
}

TEST_CASE("Integrator: no feedthrough, outputs() before step(), and on a solver of its own") {
  const double dt = 0.1;
  // As a run calls one: read its outputs during the pass, then give it the step's input.
  auto run_from_outputs = [dt](Block& b, int steps, double u) {
    double y = 0;
    for (int k = 0; k < steps; ++k) {
      y = get_or(b.outputs(), "y");
      b.step({.t = k * dt, .dt = dt}, {{"u", u}});
    }
    return y;
  };
  auto integ = make("continuous/integrator", {{"initial", 1}});
  CHECK_THAT(run_from_outputs(*integ, 11, 2),
             WithinAbs(1 + 2 * 1.0, 1e-9));  // at t = 1: the state before that step's input
  CHECK_FALSE(builtins().find("continuous/integrator")->def.feedthrough);
  CHECK(builtins().find("continuous/pid")->def.feedthrough);

  auto integ_rk4 = make("continuous/integrator", {{"initial", 0.0}, {"solver", "rk4"}});
  for (int k = 0; k < 100; ++k) integ_rk4->step({.t = k * 0.01, .dt = 0.01}, {{"u", 5.0}});
  CHECK_THAT(get_or(integ_rk4->outputs(), "y"), WithinAbs(5.0, 1e-9));
}

TEST_CASE("Transfer function and state space: their ports, feedthrough, and an s step response") {
  for (const char* name :
       {"continuous/transfer_fn", "continuous/state_space", "continuous/pid", "continuous/integrator"}) {
    const Template* t = builtins().find(name);
    REQUIRE(t != nullptr);
    CHECK(std::string(name).ends_with("/" + t->def.type));
  }
  const auto& state_space = builtins().find("continuous/state_space")->def;
  REQUIRE(state_space.inputs.size() == 1);
  CHECK(state_space.inputs[0].id == "u");
  CHECK(state_space.inputs[0].type == "numbers");
  CHECK(state_space.outputs[0].type == "numbers");
  CHECK(builtins().find("continuous/transfer_fn")->def.feedthrough);
  CHECK(state_space.feedthrough);

  auto transfer = make("continuous/transfer_fn", {{"num", "1"}, {"den", "1 1"}, {"domain", "s"}, {"solver", "rk4"}});
  double y = 0.0;
  for (int k = 0; k < 1000; ++k) y = out(*transfer, k * 0.01, {{"u", 1.0}}, "y", 0.01);
  CHECK_THAT(y, WithinAbs(1.0, 1e-3));
  auto gain = make("continuous/transfer_fn", {{"num", "[5]"}, {"den", "1"}, {"domain", "s"}});
  CHECK_THAT(out(*gain, 0.0, {{"u", 2.0}}), WithinAbs(10.0, 1e-12));

  auto model = make("continuous/state_space",
                    {{"A", "0"}, {"B", "1"}, {"C", "1"}, {"D", "0"}, {"domain", "s"}, {"solver", "rk4"}});
  Values last;
  for (int k = 0; k < 100; ++k) last = model->step(Context{.t = k * 0.01, .dt = 0.01}, {{"u", Vector{1.0}}});
  REQUIRE(get_vector(last, "y") != nullptr);
  REQUIRE(get_vector(last, "x") != nullptr);
  CHECK_THAT((*get_vector(last, "y"))[0], WithinAbs(1.0, 1e-3));
  CHECK_THAT((*get_vector(last, "x"))[0], WithinAbs(1.0, 1e-3));
}

TEST_CASE("Transfer function by Tustin reaches the dc gain") {
  auto lag = make("continuous/transfer_fn", {{"num", "2"}, {"den", "1 1"}, {"realize", "tustin"}});
  double y = 0;
  for (int k = 0; k < 2000; ++k) y = get_or(lag->step(Context{.t = k * 0.01, .dt = 0.01}, {{"u", 1.0}}), "y");
  CHECK_THAT(y, WithinAbs(2.0, 1e-6));
}

TEST_CASE("Transfer function: sample_time holds the output between samples") {
  // y[k] = u[k-1] at 0.1 s samples, in a 0.01 s run.
  auto delay = make("continuous/transfer_fn", {{"num", "1"}, {"den", "1 0"}, {"domain", "z"}, {"sample_time", 0.1}});
  std::vector<double> ys;
  for (int k = 0; k < 25; ++k)
    ys.push_back(get_or(delay->step(Context{.t = k * 0.01, .dt = 0.01}, {{"u", double(k)}}), "y"));
  CHECK(ys[0] == 0.0);
  CHECK(ys[9] == 0.0);   // held
  CHECK(ys[10] == 0.0);  // second sample: the input at t = 0
  CHECK(ys[19] == 0.0);
  CHECK(ys[20] == 10.0);  // third sample: the input at t = 0.1
  CHECK(ys[24] == 10.0);
}

TEST_CASE("Transfer function: start = steady begins at the steady state for the first input") {
  for (const char* realize : {"solver", "tustin"}) {
    auto lag =
        make("continuous/transfer_fn", {{"num", "2"}, {"den", "1 1"}, {"realize", realize}, {"start", "steady"}});
    for (int k = 0; k < 5; ++k)
      CHECK_THAT(get_or(lag->step(Context{.t = k * 0.01, .dt = 0.01}, {{"u", 3.0}}), "y"), WithinAbs(6.0, 1e-9));
  }
  auto z = make("continuous/transfer_fn", {{"num", "0.5"}, {"den", "1 -0.5"}, {"domain", "z"}, {"start", "steady"}});
  CHECK_THAT(get_or(z->step(Context{.t = 0, .dt = 0.01}, {{"u", 4.0}}), "y"), WithinAbs(4.0, 1e-12));
}

TEST_CASE("A strictly proper transfer function has no feedthrough: outputs() is what step() returns") {
  for (const Values& params :
       std::vector<Values>{{{"num", "2"}, {"den", "1 1"}}, {{"num", "0.5"}, {"den", "1 -0.5"}, {"domain", "z"}}}) {
    auto lag = make("continuous/transfer_fn", params);
    CHECK_FALSE(lag->feedthrough());
    for (int k = 0; k < 50; ++k) {
      const double before = get_or(lag->outputs(), "y");
      CHECK(get_or(lag->step(Context{.t = k * 0.01, .dt = 0.01}, {{"u", 1.0}}), "y") == before);
    }
  }
  CHECK(make("continuous/transfer_fn", {{"num", "1 0"}, {"den", "1 1"}})->feedthrough());  // biproper
  CHECK(
      make("continuous/transfer_fn", {{"num", "1"}, {"den", "1 1"}, {"realize", "tustin"}})->feedthrough());  // Tustin
  CHECK(make("continuous/transfer_fn", {{"num", "1"}, {"den", "1 1"}, {"start", "steady"}})->feedthrough());
}

TEST_CASE("A biproper transfer function gives outputs_for(u) without stepping") {
  auto h = make("continuous/transfer_fn", {{"num", "1 2"}, {"den", "1 1"}});  // D = 1
  for (int k = 0; k < 20; ++k) {
    const auto peek = h->outputs_for(Context{.t = k * 0.01, .dt = 0.01}, {{"u", 3.0}});
    REQUIRE(peek.has_value());
    CHECK(get_or(*peek, "y") == get_or(h->step(Context{.t = k * 0.01, .dt = 0.01}, {{"u", 3.0}}), "y"));
  }
  const Context ctx{.t = 0, .dt = 0.01};
  CHECK_FALSE(make("continuous/transfer_fn", {{"num", "1"}, {"den", "1 0"}, {"domain", "z"}, {"sample_time", 0.1}})
                  ->outputs_for(ctx, {})
                  .has_value());
}

namespace {

// PID (kp 2, ki 1, kd 0.5, n 20) on e = 1 - y around the plant 1/(s² + 0.4 s + 1), for 10 s with `solver` at
// `rtol`, both in continuous form under one solver, as a run integrates them (here without the engine). Returns y(10).
double closed_loop(const std::string& solver, double rtol) {
  std::unique_ptr<Block> pid = make("continuous/pid", {{"kp", 2}, {"ki", 1}, {"kd", 0.5}, {"n", 20}});
  std::unique_ptr<Block> plant = make("continuous/transfer_fn", {{"num", "1"}, {"den", "1 0.4 1"}});
  REQUIRE(pid->states() == 2);
  REQUIRE(plant->states() == 2);
  pid->integrated();
  plant->integrated();
  Context ctx{0, 0.01};
  const auto outputs = [&](double t) {
    ctx.t = t;
    const double y = get_or(plant->outputs(), "y");  // strictly proper: from its state alone
    const double u = get_or(pid->step(ctx, {{"e", 1 - y}}), "u");
    return std::pair{y, u};
  };
  outputs(0);  // the first step: the PID's derivative filter starts at e, no kick
  const auto f = [&](double t, const solve::State& s) {
    pid->set_state({s[0], s[1]});
    plant->set_state({s[2], s[3]});
    const auto [y, u] = outputs(t);
    const auto dp = pid->derivatives(ctx, {{"e", 1 - y}});
    const auto dq = plant->derivatives(ctx, {{"u", u}});
    return solve::State{dp[0], dp[1], dq[0], dq[1]};
  };
  const auto s = pid->state(), q = plant->state();
  solve::State x = {s[0], s[1], q[0], q[1]};
  auto stepper = solve::make(solver, {.rtol = rtol, .atol = rtol * 1e-3, .max_steps = 1000000});
  for (double t = 0; t < 10 - 1e-9;) {
    const double h = std::min(stepper->next_step() > 0 ? stepper->next_step() : 0.01, 10 - t);
    stepper->step(x, t, h, f);
    t += h;
  }
  plant->set_state({x[2], x[3]});
  return get_or(plant->outputs(), "y");
}

}  // namespace

TEST_CASE("PID, Integrator and a transfer function in continuous form follow the solver's tolerance") {
  std::unique_ptr<Block> integ = make("continuous/integrator", {});
  CHECK(integ->states() == 1);
  CHECK(make("continuous/integrator", {{"solver", "rk4"}})->states() == 0);  // its own solver: discrete
  CHECK(make("continuous/pid", {{"kd", 1}, {"n", 0}})->states() == 0);  // an unfiltered derivative: discrete
  integ->integrated();
  integ->set_state({2.5});
  CHECK(get_or(integ->step(Context{0, 0.01}, {{"u", 3}}), "y") == 2.5);  // outputs only: the run integrates
  CHECK(integ->derivatives(Context{0, 0.01}, {{"u", 3}}) == std::vector<double>{3});
  // The loop settles y to 1 (integral action); the error at t = 10 tracks rtol on rk45, and cvode agrees.
  const double reference = closed_loop("rk45", 1e-12);
  const double loose = std::abs(closed_loop("rk45", 1e-3) - reference),
               tight = std::abs(closed_loop("rk45", 1e-7) - reference);
  INFO("y(10) " << reference << ": rk45 off by " << loose << " at rtol 1e-3, " << tight << " at 1e-7");
  CHECK(loose > 10 * tight);
  CHECK(tight < 1e-6);
  CHECK(std::abs(reference - 1) < 0.1);
  if (std::ranges::find(solve::names(), "cvode") != solve::names().end())
    CHECK(std::abs(closed_loop("cvode", 1e-8) - reference) < 1e-5);
}

TEST_CASE("Relay switches with hysteresis, and refuses on_at below off_at; Zero-order hold samples every sample_time") {
  auto relay = make("discrete/relay", {{"on_at", 1.0}, {"off_at", -1.0}, {"on_value", 5.0}, {"off_value", -5.0}});
  check_series(
      run(*relay, 5, 0.1,
          [](double, int k) { return u_is(std::vector<double>{0, 1, 0, -1, 0}[static_cast<std::size_t>(k)]); }),
      {-5, 5, 5, -5, -5});
  CHECK_THROWS(make("discrete/relay", {{"on_at", -1.0}, {"off_at", 1.0}}));
  auto zoh = make("discrete/zoh", {{"sample_time", 0.3}});
  check_series(run(*zoh, 7, 0.1, [](double t, int) { return u_is(t); }), {0, 0, 0, 0.3, 0.3, 0.3, 0.6}, 1e-9);
}
