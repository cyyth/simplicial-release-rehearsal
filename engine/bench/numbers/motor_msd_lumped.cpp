// QA's MotorMSDLumped station (../stations/MotorMSDLumped/domain/), moved to NumericModel by hand exactly as docs/stations.md
// ("What Articula's generator changes") says the generator will emit it (#258): the same equations, on arrays.

#include "numbers/numbers.hpp"

#include <algorithm>
#include <cmath>
#include <span>

namespace motor_msd_lumped_numbers {
namespace {

using paperboat::Values;
using paperboat::get_or;
using paperboat::solve::State;

// MotorMSDLumped's parameters and constants, computed once from the props.
struct Params {
  double L = 0.0;
  double L1_L = 0.0;
  double R = 0.0;
  double R1_R = 0.0;
  double R1_T_ref = 0.0;
  double R1_T = 0.0;
  double R1_alpha = 0.0;
  double R1_R_actual = 0.0;
  double emf_fixed_phi0 = 0.0;
  double kt = 0.0;
  double emf_k = 0.0;
  double mass_L = 0.0;
  double J = 0.0;
  double m = 0.0;
  double r = 0.0;
  double mass_m = 0.0;
  double pinion_fixedR_phi0 = 0.0;
  double pinion_fixedT_s0 = 0.0;
  double pinion_ratio = 0.0;
  double ks = 0.0;
  double sd_c = 0.0;
  double b = 0.0;
  double sd_d = 0.0;
  double sd_s_rel0 = 0.0;
  double wall_s0 = 0.0;
};

// One pass over the equations: the inputs, then each unknown in solving order.
struct Vars {
  double u = 0.0;
  double R1_v = 0.0;
  double R1_LossPower = 0.0;
  double R1_n_v = 0.0;
  double emf_tau = 0.0;
  double pinion_flangeT_f = 0.0;
  double sd_f_c = 0.0;
  double sd_f_d = 0.0;
  double sd_lossPower = 0.0;
  double sd_f = 0.0;
  double mass_a = 0.0;
  double der_sd_v_rel = 0.0;
  double der_mass_v = 0.0;
  double der_v = 0.0;
  double der_sd_s_rel = 0.0;
  double v = 0.0;
  double emf_w = 0.0;
  double emf_v = 0.0;
  double L1_v = 0.0;
  double der_L1_i = 0.0;
  double der_emf_flange_phi = 0.0;
  double der_emf_phi = 0.0;
  double mass_v = 0.0;
  double der_vs_flange_s = 0.0;
  double der_pinion_flangeT_s = 0.0;
  double der_mass_s = 0.0;
  double x = 0.0;
  double mass_s = 0.0;
  double pinion_flangeT_s = 0.0;
  double emf_flange_phi = 0.0;
  double emf_phi = 0.0;
  double vs_flange_s = 0.0;
};

[[maybe_unused]] Params params_of([[maybe_unused]] const Values& in) {
  Params p_;
  p_.L = get_or(in, "L");
  p_.L1_L = p_.L;
  p_.R = get_or(in, "R");
  p_.R1_R = p_.R;
  p_.R1_T_ref = 300.15;
  p_.R1_T = p_.R1_T_ref;
  p_.R1_alpha = 0.0;
  p_.R1_R_actual = (p_.R1_R * (1.0 + (p_.R1_alpha * (p_.R1_T - p_.R1_T_ref))));
  p_.emf_fixed_phi0 = 0.0;
  p_.kt = get_or(in, "kt");
  p_.emf_k = p_.kt;
  p_.mass_L = 0.0;
  p_.J = get_or(in, "J");
  p_.m = get_or(in, "m");
  p_.r = get_or(in, "r");
  p_.mass_m = (p_.m + (p_.J / std::pow(p_.r, 2.0)));
  p_.pinion_fixedR_phi0 = 0.0;
  p_.pinion_fixedT_s0 = 0.0;
  p_.pinion_ratio = (1.0 / p_.r);
  p_.ks = get_or(in, "ks");
  p_.sd_c = p_.ks;
  p_.b = get_or(in, "b");
  p_.sd_d = p_.b;
  p_.sd_s_rel0 = 0.0;
  p_.wall_s0 = 0.0;
  return p_;
}

State start([[maybe_unused]] const Values& in, [[maybe_unused]] const Params& p_) {
  return {0.0, 0.0, get_or(in, "L1_i_start")};
}

class MotorMSDLumped final : public paperboat::NumericModel {
 public:
  explicit MotorMSDLumped(const Values& props) : MotorMSDLumped(props, params_of(props)) {}

  void derivatives_into(double t, std::span<const double> x, std::span<const double> u,
                        std::span<double> dx) const override {
    const Vars v = eval(t, x, u);
    dx[0] = v.der_sd_v_rel;
    dx[1] = v.der_sd_s_rel;
    dx[2] = v.der_L1_i;
  }

  void outputs_into(double t, std::span<const double> x, std::span<const double> u,
                    std::span<double> y) const override {
    const Vars v = eval(t, x, u);
    y[0] = v.x;
    y[1] = v.v;
  }

  std::vector<paperboat::Entity> entities(const std::string&, double) const override { return {}; }

 private:
  MotorMSDLumped(const Values& props, Params p)
      : NumericModel(start(props, p)), p_(p) {}  // the run's solver (Run menu)

  Vars eval([[maybe_unused]] double t, [[maybe_unused]] std::span<const double> x,
            [[maybe_unused]] std::span<const double> u) const {
    Vars v;
    v.u = u[0];
    v.R1_v = (p_.R1_R_actual * x[2]);
    v.R1_LossPower = (v.R1_v * x[2]);
    v.R1_n_v = (v.u - v.R1_v);
    v.emf_tau = ((-p_.emf_k) * x[2]);
    v.pinion_flangeT_f = (p_.pinion_ratio * v.emf_tau);
    v.sd_f_c = (p_.sd_c * (x[1] - p_.sd_s_rel0));
    v.sd_f_d = (p_.sd_d * x[0]);
    v.sd_lossPower = (v.sd_f_d * x[0]);
    v.sd_f = (v.sd_f_c + v.sd_f_d);
    v.mass_a = ((v.sd_f - v.pinion_flangeT_f) / p_.mass_m);
    v.der_sd_v_rel = (-v.mass_a);
    v.der_mass_v = v.mass_a;
    v.der_v = v.mass_a;
    v.der_sd_s_rel = x[0];
    v.v = (-x[0]);
    v.emf_w = (p_.pinion_ratio * v.v);
    v.emf_v = (p_.emf_k * v.emf_w);
    v.L1_v = (v.R1_n_v - v.emf_v);
    v.der_L1_i = (v.L1_v / p_.L1_L);
    v.der_emf_flange_phi = v.emf_w;
    v.der_emf_phi = v.emf_w;
    v.mass_v = v.v;
    v.der_vs_flange_s = v.v;
    v.der_pinion_flangeT_s = v.v;
    v.der_mass_s = v.v;
    v.x = (p_.wall_s0 - x[1]);
    v.mass_s = (v.x - (0.5 * p_.mass_L));
    v.pinion_flangeT_s = (v.mass_s + ((-0.5) * p_.mass_L));
    v.emf_flange_phi = ((p_.pinion_ratio * (v.pinion_flangeT_s - p_.pinion_fixedT_s0)) + p_.pinion_fixedR_phi0);
    v.emf_phi = (v.emf_flange_phi - p_.emf_fixed_phi0);
    v.vs_flange_s = v.x;
    return v;
  }

  Params p_;
};

}  // namespace

void register_motor_msd_lumped(paperboat::Registry& registry) {
  registry.add_connector(
      "motor-msd-lumped", "RealInput",
      nlohmann::json::parse("{\"handle\":\"triangle\",\"kind\":\"input\",\"size\":8,\"weight\":1.2}"));
  registry.add_connector(
      "motor-msd-lumped", "RealOutput",
      nlohmann::json::parse(
          "{\"alt\":\"filled\",\"handle\":\"circle\",\"kind\":\"output\",\"size\":8,\"weight\":1.2}"));
  registry.add(paperboat::define_object<MotorMSDLumped>(
      "motor-msd-lumped",
      {.type = "motor-msd-lumped",
       .label = "MotorMSDLumped",
       .role = "body",
       .props = {{.id = "R", .default_value = 1.0, .unit = "Ohm"},
                 {.id = "L", .default_value = 0.01, .unit = "H"},
                 {.id = "kt", .default_value = 0.05, .unit = "N.m/A"},
                 {.id = "J", .default_value = 1e-04, .unit = "kg.m2"},
                 {.id = "r", .default_value = 0.01, .unit = "m"},
                 {.id = "m", .default_value = 1.0, .unit = "kg"},
                 {.id = "ks", .default_value = 100.0, .unit = "N/m"},
                 {.id = "b", .default_value = 2.0, .unit = "N.s/m"},
                 {.id = "L1_i_start", .default_value = 0.0, .unit = "A"}},
       .links = {},
       .block = paperboat::
           BlockDef{.type = "motor-msd-lumped",
                    .label = "MotorMSDLumped",
                    .kind = paperboat::Kind::Source,
                    .inputs = {{"u", "signal", "V"}},
                    .outputs = {{"x", "signal", "m"}, {"v", "signal", "m/s"}},
                    .params = {},
                    .feedthrough =
                        false,
                    .view =
                        {.icon = nlohmann::json::parse(
                             "{\"g\":[],\"ports\":[{\"at\":50,\"class\":\"RealInput\",\"id\":\"u\",\"side\":\"left\"},{\"at\":35,\"class\":\"RealOutput\",\"id\":\"x\",\"side\":\"right\"},{\"at\":65,\"class\":\"RealOutput\",\"id\":\"v\",\"side\":\"right\"}]}")}},
       .description = "DC motor driving a mass-spring-damper through a rack and pinion"}));
}

}  // namespace motor_msd_lumped_numbers
