// signal/generator: The parent: f(t) as an expression `f` (config, or a text param a user edits) over t and

#include <algorithm>
#include <cmath>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "common.hpp"
#include "paperboat/toolkit/bases.hpp"
#include "paperboat/toolkit/expression.hpp"

namespace paperboat::toolkit::signal {
namespace {

// f(t) from an expression over t, the block's number params (Sine, Step…), and its
// wired inputs (f(t)).
class Expression final : public NumericBlock {
 public:
  Expression(const BlockDef& def, const Values& params, const Config& config)
      : f_(text_of(config), names(def, text_of(config))),
        params_(params),
        values_(f_.variables().size(), 0.0),
        break_at_(over_params(config, "break_at")),
        break_every_(over_params(config, "break_every")) {}

  void step_into(const Context& ctx, Ports ports) override {
    if (bound_ != ports_version()) bind();
    const auto t_at = t_input_;
    clocked_ = t_at < 0 || !ports.wired(static_cast<std::size_t>(t_at));
    double t = clocked_ ? ctx.t : ports.in[static_cast<std::size_t>(t_at)];
    // at its breaks (a Step's jump, a Square's edge, #126): the value past one a step starts on, and before the
    // one it ends on
    if (clocked_ && break_at_) t = breaks_.at(t, ctx.minor, [this](double x) { return next_breakpoint(x); });
    for (std::size_t i = 0; i < sources_.size(); ++i) {
      const auto& source = sources_[i];
      if (source.kind == Source::Time) values_[i] = t;
      else if (source.kind == Source::Param) values_[i] = source.value;
      else values_[i] = source.input >= 0 ? ports.in[static_cast<std::size_t>(source.input)] : 0.0;  // unwired: 0
    }
    ports.out[0] = f_(values_);
  }
  // On the run's clock, its next break: break_at, then every break_every after (none: only the one), where the
  // run ends a step (#126), as at a Pulse's edge.
  double next_breakpoint(double t) const override {
    constexpr double none = std::numeric_limits<double>::infinity();
    if (!clocked_ || !break_at_) return none;
    if (!breaks_known_) {  // of the params alone, which an instance keeps (a change makes the block again): once (#258)
      break_at_value_ = of_params(*break_at_);
      break_every_value_ = break_every_ ? of_params(*break_every_) : 0;
      breaks_known_ = true;
    }
    const double at = break_at_value_, every = break_every_value_;
    const double eps = 1e-9 * std::max(1.0, std::abs(t));
    if (t < at - eps) return at;
    if (!(every > 0)) return none;
    return at + (std::floor((t + eps - at) / every) + 1) * every;
  }
  bool stateless() const override { return true; }  // f(t): values_ is scratch, not state

  // For a block with `inputs_from` (f(t)), any free name in `text` is an input; for a
  // fixed-formula generator (Sine, Step…), only `t` and the block's number/enum params.
  static std::vector<std::string> names(const BlockDef& def, std::string_view text) {
    if (!def.inputs_from.empty()) return toolkit::Expression::free_names(text);
    std::vector<std::string> out{"t"};
    for (const auto& p : def.params)
      if (p.is_number() || p.type == "enum") out.push_back(p.id);  // an enum by its index
    return out;
  }
  static std::string text_of(const Config& config, const std::string& key = "f") {
    auto it = config.find(key);
    return it == config.end() ? "" : it->second;
  }
  // A break time, an expression over the params (config `break_at`, `break_every`), if the definition has one
  static std::optional<toolkit::Expression> over_params(const Config& config, const std::string& key) {
    const auto text = text_of(config, key);
    if (text.empty()) return std::nullopt;
    return toolkit::Expression(text, toolkit::Expression::free_names(text));
  }

 private:
  // Where each of f's variables comes from, found once its ports are known (#258): t, a param's value, or an input.
  struct Source {
    enum Kind { Time, Param, Input } kind = Input;
    double value = 0;  // a param's
    int input = -1;  // an input's place; -1: none of that name
  };
  void bind() {
    const auto& ids = input_ids();
    const auto place = [&](const std::string& name) {
      const auto it = std::ranges::find(ids, name);
      return it == ids.end() ? -1 : static_cast<int>(it - ids.begin());
    };
    t_input_ = place("t");
    sources_.clear();
    for (const auto& name : f_.variables()) {
      if (name == "t") sources_.push_back({.kind = Source::Time});
      else if (params_.contains(name)) sources_.push_back({.kind = Source::Param, .value = get_or(params_, name)});
      else sources_.push_back({.kind = Source::Input, .input = place(name)});
    }
    bound_ = ports_version();
  }
  std::vector<Source> sources_;
  std::uint64_t bound_ = ~std::uint64_t{0};  // the ports_version() bind() read
  int t_input_ = -1;
  double of_params(const toolkit::Expression& e) const {
    std::vector<double> v;
    for (const auto& name : e.variables()) v.push_back(get_or(params_, name));
    return e(v);
  }
  toolkit::Expression f_;
  Values params_;
  std::vector<double> values_;
  std::optional<toolkit::Expression> break_at_, break_every_;
  mutable bool breaks_known_ = false;  // break_at_value_ and break_every_value_ are of_params' of them
  mutable double break_at_value_ = 0, break_every_value_ = 0;
  bool clocked_ = true;
  Breaks breaks_;
};

}  // namespace

void add_generator(Registry& registry) {
  // The parent: f(t) as an expression `f` (config, or a text param a user edits) over t and
  // the params a definition adds. Not in a palette by itself.
  Template generator;
  generator.name = "signal/generator";
  generator.def = generator_def("generator", "Generator");
  generator.def.elementwise = true;
  // each variable a vector or a number, element by element
  generator.config = {{"f", "0"}};
  generator.extendable = true;
  generator.abstract = true;
  generator.check = [](const BlockDef& def, const Config& config) {
    try {
      const auto text = Expression::text_of(config);
      const toolkit::Expression f(text, Expression::names(def, text));
    } catch (const ExpressionError& err) {
      throw ExpressionError("f: " + std::string(err.what()));
    }
    for (const char* key : {"break_at", "break_every"}) {  // over the params only
      const auto text = Expression::text_of(config, key);
      if (text.empty()) continue;
      auto params = Expression::names(def, text);
      std::erase(params, "t");
      try {
        const toolkit::Expression e(text, params);
      } catch (const ExpressionError& err) {
        throw ExpressionError(std::string(key) + ": " + err.what());
      }
    }
  };
  // Each definition on it makes its own Template (a copy); fixed-formula generators check
  // their names at load time, while `inputs_from` blocks take any free names in `f`.
  generator.make = [](const Values& params, const Config& config) -> std::unique_ptr<Block> {
    BlockDef def;
    def.inputs_from = "f";
    try {
      return std::make_unique<Expression>(def, params, config);
    } catch (const ExpressionError& err) {
      throw ExpressionError("f: " + std::string(err.what()));
    }
  };
  registry.add(std::move(generator));
}

}  // namespace paperboat::toolkit::signal
