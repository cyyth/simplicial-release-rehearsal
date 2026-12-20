// The station ABI (paperboat/system.h, #256): a station's systems (its Models, f and g) and its runs on the
// clock, a major step at a time, for a host that keeps its handles as integers. Samples leave as flat records.
#include "paperboat/system.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <stop_token>
#include <span>
#include <stdexcept>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include <paperboat/toolkit/model.hpp>
#include <paperboat/toolkit/number.hpp>
#include <paperboat/toolkit/series_data.hpp>

#include "../../toolkit/src/base/series_shared.hpp"
#include "paperboat/core/executor.hpp"
#include "paperboat/core/page.hpp"
#include "paperboat/core/sample.hpp"
#include "paperboat/core/system.hpp"

static_assert(sizeof(pb_record) == 32, "pb_record is 32 bytes on every target");
static_assert(offsetof(pb_record, node) == 0 && offsetof(pb_record, port) == 4 && offsetof(pb_record, kind) == 8 &&
                  offsetof(pb_record, components) == 12 && offsetof(pb_record, t) == 16 &&
                  offsetof(pb_record, first) == 24 && offsetof(pb_record, count) == 28 && alignof(pb_record) == 8,
              "pb_record's layout is the one system.h gives hosts");

namespace paperboat::core {
namespace {

namespace tk = toolkit;

// A call refused with its status and why.
struct Refused {
  int32_t status;
  std::string what;
};

std::string& last_error() {
  static std::string error;
  return error;
}

SystemOpener& opener() {
  static SystemOpener open;
  return open;
}

const Station*& station() {
  static const Station* open = nullptr;
  return open;
}

const Station& opened() {
  if (!station()) throw Refused{PB_E_STATE, "no station: call pb_open first"};
  return *station();
}

// Runs `f`, turning what it throws into a status and pb_error's message.
template <class F>
int32_t guarded(F&& f) {
  try {
    last_error().clear();
    return f();
  } catch (const Refused& r) {
    last_error() = r.what;
    return r.status;
  } catch (const std::bad_alloc&) {
    last_error() = "out of memory";
    return PB_E_FAILED;
  } catch (const std::exception& e) {
    last_error() = e.what();
    return PB_E_FAILED;
  } catch (...) {  // reported, not hidden: never out of an extern "C" function (a trap in WebAssembly)
    last_error() = "an exception that is not a std::exception";
    return PB_E_FAILED;
  }
}

// The same for a call that returns text: null when it was refused.
template <class F>
const char* guarded_text(F&& f) {
  const char* out = nullptr;
  guarded([&] {
    out = f();
    return PB_OK;
  });
  return out;
}

json parsed(const char* text, std::size_t size, const char* what) {
  if (size == 0) return nullptr;
  if (!text) throw Refused{PB_E_ARGUMENT, std::string(what) + ": a null pointer with a size"};
  try {
    return json::parse(std::string_view(text, size));
  } catch (const json::exception& e) {
    throw Refused{PB_E_ARGUMENT, std::string(what) + ": not JSON: " + e.what()};
  }
}

// ---- Systems ----

struct Port {
  std::string id, unit;
};

struct System {
  std::string type;
  json props;
  StationObjects objects;  // the one instance
  tk::Model* model = nullptr;
  tk::NumericModel* numeric = nullptr;  // the Model, when it is one of numbers: u, x and y cross as they are (#258)
  std::optional<std::string> linked;  // its linked block's type
  std::vector<Port> inputs, outputs, states, parameters, discrete;
  std::size_t events = 0;  // its event functions: counted once (Model::events gives the same number on every call)
  std::vector<double> parameter_values;
};

std::map<int32_t, std::unique_ptr<System>>& systems() {
  static std::map<int32_t, std::unique_ptr<System>> all;
  return all;
}

int32_t next_handle() {
  static int32_t next = 0;
  if (next == INT32_MAX) throw Refused{PB_E_FAILED, "out of handles"};
  return ++next;
}

System& system_of(int32_t handle) {
  const auto it = systems().find(handle);
  if (it == systems().end()) throw Refused{PB_E_NOT_FOUND, "no system " + tk::integer_text(handle)};
  return *it->second;
}

const std::vector<Port>& ports(const System& s, int32_t what) {
  switch (what) {
    case PB_STATES: return s.states;
    case PB_INPUTS: return s.inputs;
    case PB_OUTPUTS: return s.outputs;
    case PB_PARAMETERS: return s.parameters;
    case PB_DISCRETE: return s.discrete;
    case PB_EVENTS:
      throw Refused{PB_E_ARGUMENT, "event functions have no names: PB_EVENTS is for pb_system_count only"};
    default:
      throw Refused{PB_E_ARGUMENT, "no such list " + tk::integer_text(what) +
                                       ": PB_STATES, PB_INPUTS, PB_OUTPUTS, PB_PARAMETERS, PB_DISCRETE or PB_EVENTS"};
  }
}

const Port& port_at(const System& s, int32_t what, int32_t index) {
  const auto& list = ports(s, what);
  if (index < 0 || static_cast<std::size_t>(index) >= list.size())
    throw Refused{PB_E_ARGUMENT,
                  "index " + tk::integer_text(index) + " out of range: there are " + tk::integer_text(list.size())};
  return list[static_cast<std::size_t>(index)];
}

void require(const void* p, const char* what) {
  if (!p) throw Refused{PB_E_ARGUMENT, std::string(what) + " is null"};
}

void require_buffer(const void* p, size_t bytes, const char* what) {
  require(p, what);
#if defined(__wasm__)
  const uint64_t address = reinterpret_cast<uintptr_t>(p);
  const uint64_t length = bytes;
  const uint64_t memory_bytes = static_cast<uint64_t>(__builtin_wasm_memory_size(0)) * 65536;
  if (address > memory_bytes || length > memory_bytes - address)
    throw Refused{PB_E_ARGUMENT, std::string(what) + " is outside the module's memory"};
#else
  (void)bytes;
#endif
}

tk::SeriesData copy_series_data(const char* node, size_t node_size, const double* times, const double* values,
                                uint32_t rows, uint32_t columns, int32_t interpolation, std::string& id) {
  if (node_size > id.max_size()) throw Refused{PB_E_ARGUMENT, "node is too long"};
  require_buffer(node, node_size, "node");
  id.assign(node, node_size);
  if (interpolation != PB_TABLE_LINEAR && interpolation != PB_TABLE_HOLD)
    throw Refused{PB_E_ARGUMENT, id + ": interpolation must be PB_TABLE_LINEAR or PB_TABLE_HOLD"};
  const std::size_t width = columns;
  const std::size_t max_rows = std::vector<double>().max_size();
  if (rows == 0 || columns == 0 || rows > max_rows || width > max_rows ||
      static_cast<std::size_t>(rows) > std::numeric_limits<std::size_t>::max() / width ||
      static_cast<std::size_t>(rows) * width > max_rows)
    throw Refused{PB_E_ARGUMENT, id + ": invalid series dimensions"};
  require_buffer(times, static_cast<std::size_t>(rows) * sizeof(double), "times");
  const std::size_t count = static_cast<std::size_t>(rows) * width;
  require_buffer(values, count * sizeof(double), "values");
  for (uint32_t i = 0; i < rows; ++i)
    if (std::isnan(times[i]) || (i && times[i] < times[i - 1]))
      throw Refused{PB_E_ARGUMENT, id + ": invalid series time at row " + tk::integer_text(i)};
  return {.times = {times, times + rows}, .values = {values, values + count}, .hold = interpolation == PB_TABLE_HOLD};
}

// u as a NumericModel sees it: the host's array (#258).
std::span<const double> numbers_in(const System& s, const double* u) {
  if (!s.inputs.empty()) require(u, "u");
  return {u, s.inputs.size()};
}

std::span<const double> numbers_of_state(const System& s, const double* x) {
  if (!s.states.empty()) require(x, "x");
  return {x, s.states.size()};
}

// The inputs a Model sees: u by its linked block's input ids.
tk::Values inputs_of(const System& s, const double* u) {
  tk::Values in;
  if (!s.inputs.empty()) require(u, "u");
  for (std::size_t i = 0; i < s.inputs.size(); ++i) in[s.inputs[i].id] = u[i];
  return in;
}

tk::solve::State state_of(const System& s, const double* x) {
  if (!s.states.empty()) require(x, "x");
  return tk::solve::State(x, x + s.states.size());
}

// Outputs by the linked block's output ids, each a number. Throws std::runtime_error for one missing or not a number.
void write_outputs(const std::vector<Port>& outputs, const tk::Values& values, double* y) {
  if (!outputs.empty()) require(y, "y");
  for (std::size_t i = 0; i < outputs.size(); ++i) {
    const auto it = values.find(outputs[i].id);
    // a run fails with these (PB_E_FAILED), so they are the run's own errors
    if (it == values.end()) throw std::runtime_error("output " + outputs[i].id + " wasn't given");
    const double* v = std::get_if<double>(&it->second);
    if (!v) throw std::runtime_error("output " + outputs[i].id + " isn't a number");
    y[i] = *v;
  }
}

// ---- Runs ----

struct Input {
  enum class Kind { None, Table, Callback } kind = Kind::None;
  std::vector<double> times, values;
  int32_t interpolation = PB_TABLE_LINEAR;
};

pb_host_input_fn host_fn = nullptr;
void* host_user = nullptr;

double host_input(int32_t run, int32_t input, double t) { return host_fn ? host_fn(host_user, run, input, t) : 0.0; }

// A system run's input, as a source block: f(t), evaluated at every step of the run's solver, and with a table's
// rows as breakpoints, so no step goes past a corner.
class InputBlock final : public tk::Block {
 public:
  InputBlock(const Input& input, int32_t run, int32_t index) : input_(input), run_(run), index_(index) {}
  tk::Values step(const tk::Context& ctx, const tk::Values&) override {
    return {{"y", input_.kind == Input::Kind::Table
                      ? tk::table_at<tk::TableUse::SystemInput>(input_.times, input_.values,
                                                                input_.interpolation == PB_TABLE_HOLD, ctx.t)
                      : host_input(run_, index_, ctx.t)}};
  }
  bool stateless() const override { return true; }
  double next_breakpoint(double t) const override {
    if (input_.kind != Input::Kind::Table) return tk::Block::next_breakpoint(t);
    const auto it = std::upper_bound(input_.times.begin(), input_.times.end(), t);
    return it == input_.times.end() ? tk::Block::next_breakpoint(t) : *it;
  }

 private:
  const Input& input_;
  int32_t run_, index_;
};

constexpr const char* kSystemNode = "system";

struct RunState {
  int32_t handle = 0;
  int32_t system = 0;  // a system run's system, else 0
  json graph, station, variables, settings;
  std::vector<Input> inputs;  // a system run's, by input index
  // a system run's catalog: the station's and a source per given input
  std::unique_ptr<tk::Catalog> catalog;
  std::vector<std::unique_ptr<tk::Template>> sources;
  Station spec;
  std::unique_ptr<SteppedRun> run;
  bool stepped = false;
  std::string error;  // the run's last error log
  // records since the last pb_run_records, and those it handed out
  std::vector<pb_record> pending, records;
  std::vector<double> pending_values, values;
  std::string pending_text, text;
  std::vector<std::string> names;
  std::map<std::string, uint32_t, std::less<>> name_index;
  std::string pending_messages, messages;
  std::vector<Port> outputs;  // a system run's output ports (its own copy: the system may be freed while it runs)
  std::vector<double> y;      // ... and their values at the last pass
  // a page's run (pb_page_run): what the host gave in its last poll, until the run takes it
  tk::KeySet keys;
  std::optional<json> tuned;
  std::optional<double> speed;

  // a sample's series (Sample::series) → its node's and port's names, once looked up (#258); PB_NONE: not yet
  std::vector<std::pair<uint32_t, uint32_t>> series_names;

  uint32_t name(std::string_view n) {
    if (const auto it = name_index.find(n); it != name_index.end()) return it->second;
    const auto i = static_cast<uint32_t>(names.size());
    names.emplace_back(n);
    name_index.emplace(n, i);
    return i;
  }

  void take(std::span<const Sample> samples) {
    for (const auto& s : samples) {
      if (s.series >= series_names.size()) series_names.resize(s.series + 1, {PB_NONE, PB_NONE});
      auto& known = series_names[s.series];
      if (known.first == PB_NONE) known = {name(s.node), name(s.port)};
      pb_record r{.node = known.first,
                  .port = known.second,
                  .kind = PB_RECORD_NUMBER,
                  .components = PB_NONE,
                  .t = s.t,
                  .first = 0,
                  .count = 1};
      const uint32_t index = s.index ? PB_RECORD_INDEX : 0u;
      if (const double* v = std::get_if<double>(&s.v)) {
        r.first = static_cast<uint32_t>(pending_values.size());
        pending_values.push_back(*v);
      } else if (const auto* vec = std::get_if<std::vector<double>>(&s.v)) {
        r.kind = PB_RECORD_VECTOR;
        r.first = static_cast<uint32_t>(pending_values.size());
        r.count = static_cast<uint32_t>(vec->size());
        pending_values.insert(pending_values.end(), vec->begin(), vec->end());
      } else {
        const auto& str = std::get<std::string>(s.v);
        r.kind = PB_RECORD_TEXT;
        r.first = static_cast<uint32_t>(pending_text.size());
        r.count = static_cast<uint32_t>(str.size());
        pending_text += str;
      }
      if (s.components != nullptr && !s.components->components.empty()) {  // read now: it points into the run's graph
        json components = json::array();
        for (const auto& c : s.components->components) {
          json one = {{"id", c.id}};
          if (!c.unit.empty()) one["unit"] = c.unit;
          components.push_back(std::move(one));
        }
        r.components = name(components.dump());
      }
      r.kind |= index;
      pending.push_back(r);
    }
  }
  // The records taken since the last call, handed out (pb_run_records): how many.
  int32_t hand_out() {
    records = std::exchange(pending, {});
    values = std::exchange(pending_values, {});
    text = std::exchange(pending_text, {});
    return static_cast<int32_t>(records.size());
  }

  void emit(const json& m) {
    if (m.value("type", "") == "log" && m.value("level", "") == "error") error = m.value("text", "");
    pending_messages += m.dump();
    pending_messages += '\n';
  }

  void start() {
    run = std::make_unique<SteppedRun>(
        "run-" + tk::integer_text(handle), graph, station, spec, [this](const json& m) { emit(m); }, settings,
        variables, [this](std::span<const Sample> samples) { take(samples); });
  }
};

std::map<int32_t, std::unique_ptr<RunState>>& runs() {
  static std::map<int32_t, std::unique_ptr<RunState>> all;
  return all;
}

RunState& run_of(int32_t handle) {
  const auto it = runs().find(handle);
  if (it == runs().end()) throw Refused{PB_E_NOT_FOUND, "no run " + tk::integer_text(handle)};
  return *it->second;
}

Input& input_to_give(int32_t run, int32_t input) {
  RunState& r = run_of(run);
  if (r.system == 0) throw Refused{PB_E_ARGUMENT, "a flow's inputs are its blocks: only a system run takes inputs"};
  if (r.run) throw Refused{PB_E_STATE, "the run has started: give its inputs before its first step"};
  if (input < 0 || static_cast<std::size_t>(input) >= r.inputs.size())
    throw Refused{PB_E_ARGUMENT,
                  "input " + tk::integer_text(input) + " out of range: there are " + tk::integer_text(r.inputs.size())};
  return r.inputs[static_cast<std::size_t>(input)];
}

// A system run's graph: its linked block, each given input from a source of its own.
void build_system_run(RunState& r) {
  const System& s = system_of(r.system);
  const Station& base = opened();
  r.catalog = std::make_unique<tk::Catalog>(*base.catalog);
  json nodes = json::array(), edges = json::array();
  if (s.linked) nodes.push_back({{"id", kSystemNode}, {"type", *s.linked}});
  for (std::size_t i = 0; i < r.inputs.size(); ++i) {
    if (r.inputs[i].kind == Input::Kind::None) continue;
    const std::string id = "pb-input-" + tk::integer_text(i);
    auto t = std::make_unique<tk::Template>();
    t->name = "pb/" + id;
    t->def.type = id;
    t->def.label = "Input " + s.inputs[i].id;
    t->def.kind = tk::Kind::Source;
    t->def.outputs = {{"y"}};
    t->def.sample_time = "continuous";
    t->make = [&input = r.inputs[i], run = r.handle, index = static_cast<int32_t>(i)](
                  const tk::Values&, const tk::Config&) { return std::make_unique<InputBlock>(input, run, index); };
    r.catalog->entries.push_back({.def = t->def, .from = t.get(), .config = {}, .group = "pb", .linked = false});
    r.sources.push_back(std::move(t));
    nodes.push_back({{"id", id}, {"type", id}});
    edges.push_back({{"from", {id, "y"}}, {"to", {kSystemNode, s.inputs[i].id}}});
  }
  r.graph = {{"nodes", std::move(nodes)}, {"edges", std::move(edges)}};
  r.station = {{"objects", {{{"id", kSystemNode}, {"type", s.type}, {"props", s.props}}}}};
  r.spec = base;
  r.spec.catalog = r.catalog.get();
}

// ---- The Station page (ABI 2) ----

struct PageState {
  Station spec;  // the open station, with the page's flow file (--psf)
  std::unique_ptr<Page> page;
  std::string out;  // the text it last returned
  std::vector<SeriesInput> series;  // copied page inputs, consumed by the next pb_page_run
};

std::map<int32_t, std::unique_ptr<PageState>>& pages() {
  static std::map<int32_t, std::unique_ptr<PageState>> all;
  return all;
}

PageState& page_of(int32_t handle) {
  const auto it = pages().find(handle);
  if (it == pages().end()) throw Refused{PB_E_NOT_FOUND, "no page " + tk::integer_text(handle)};
  return *it->second;
}

// The host's side of a page's run: paperboat_host.emit, .records and .poll in a module (station_module.cpp)
pb_host_emit_fn page_emit = nullptr;
pb_host_records_fn page_records = nullptr;
pb_host_poll_fn page_poll = nullptr;
void* page_user = nullptr;

// What a page answers, as text: a PageError as {"error", "kind", "at"}
const char* answer(PageState& p, const json& out) {
  p.out = out.dump();
  return p.out.c_str();
}
json page_error(const PageError& e) {
  return {
      {"error", e.what()}, {"kind", e.kind == PageError::Kind::variables ? "variables" : "station"}, {"at", e.where}};
}

void forget_all() {
  runs().clear();
  pages().clear();
  systems().clear();
}

}  // namespace

void set_system_opener(SystemOpener open) { opener() = std::move(open); }

void close_system() {
  forget_all();
  station() = nullptr;
}

}  // namespace paperboat::core

using namespace paperboat::core;
namespace tk = paperboat::toolkit;

extern "C" {

uint32_t pb_abi(void) { return PB_SYSTEM_ABI; }

void* pb_alloc(size_t size) { return std::malloc(size == 0 ? 1 : size); }

void pb_free(void* p) { std::free(p); }

const char* pb_error(void) { return last_error().c_str(); }

int32_t pb_open(const char* descriptor, size_t size) {
  return guarded([&] {
    if (station()) throw Refused{PB_E_STATE, "the station is open already"};
    if (!opener()) throw Refused{PB_E_STATE, "this build has no station to open"};
    if (size > 0) require(descriptor, "descriptor");
    station() = &opener()(std::string_view(descriptor ? descriptor : "", size));
    return PB_OK;
  });
}

int32_t pb_system_new(const char* type, size_t type_size, const char* props, size_t props_size) {
  return guarded([&] {
    const Station& st = opened();
    if (type_size > 0) require(type, "type");
    auto s = std::make_unique<System>();
    s->type.assign(type ? type : "", type_size);
    const tk::ObjectEntry* entry = st.catalog->find_object(s->type);
    if (!entry) throw Refused{PB_E_NOT_FOUND, "no station object type " + s->type};
    s->props = parsed(props, props_size, "props");
    if (s->props.is_null()) s->props = json::object();
    if (!s->props.is_object()) throw Refused{PB_E_ARGUMENT, "props: a JSON object"};
    try {
      s->objects =
          make_station({{"objects", {{{"id", kSystemNode}, {"type", s->type}, {"props", s->props}}}}}, *st.catalog);
    } catch (const GraphError& e) {
      throw Refused{PB_E_ARGUMENT, e.what()};
    }
    s->model = dynamic_cast<tk::Model*>(s->objects.front().instance.get());
    if (!s->model) throw Refused{PB_E_ARGUMENT, s->type + " isn't a system: its instance isn't a Model"};
    if (entry->def.block) {
      s->linked = entry->def.block->type;
      for (const auto& p : entry->def.block->inputs) s->inputs.push_back({p.id, p.unit});
      for (const auto& p : entry->def.block->outputs) s->outputs.push_back({p.id, p.unit});
    }
    s->numeric = dynamic_cast<tk::NumericModel*>(s->model);
    if (s->numeric) {  // u and y in the order the ABI lists them
      std::vector<std::string> in, out;
      for (const auto& p : s->inputs) in.push_back(p.id);
      for (const auto& p : s->outputs) out.push_back(p.id);
      s->numeric->set_ports(std::move(in), std::move(out));
    }
    const auto states = s->model->states();
    if (states.size() != s->model->x().size())
      throw Refused{PB_E_FAILED, s->type + " names " + tk::integer_text(states.size()) + " states for " +
                                     tk::integer_text(s->model->x().size())};
    for (const auto& st_def : states) s->states.push_back({st_def.id, st_def.unit});
    const auto discrete = s->model->discrete_states();
    if (discrete.size() != s->model->d().size())
      throw Refused{PB_E_FAILED, s->type + " names " + tk::integer_text(discrete.size()) + " discrete states for " +
                                     tk::integer_text(s->model->d().size())};
    for (const auto& d_def : discrete) s->discrete.push_back({d_def.id, d_def.unit});
    if (s->numeric) {
      s->events = s->numeric->event_count();
    } else {  // its event functions, counted once: at t = 0, its start, every input at 0
      tk::Values zero;
      for (const auto& in : s->inputs) zero[in.id] = 0.0;
      s->events = s->model->events(0, s->model->x(), zero).size();
    }
    for (const auto& p : entry->def.props) {
      if (!p.is_number()) continue;
      s->parameters.push_back({p.id, p.unit});
      s->parameter_values.push_back(number_param(s->props, p.id, p.default_value));
    }
    const int32_t handle = next_handle();
    systems().emplace(handle, std::move(s));
    return handle;
  });
}

int32_t pb_system_free(int32_t system) {
  return guarded([&] {
    system_of(system);
    systems().erase(system);
    return PB_OK;
  });
}

int32_t pb_system_count(int32_t system, int32_t what) {
  return guarded([&] {
    const System& s = system_of(system);
    return static_cast<int32_t>(what == PB_EVENTS ? s.events : ports(s, what).size());
  });
}

const char* pb_system_name(int32_t system, int32_t what, int32_t index) {
  return guarded_text([&] { return port_at(system_of(system), what, index).id.c_str(); });
}

const char* pb_system_unit(int32_t system, int32_t what, int32_t index) {
  return guarded_text([&] { return port_at(system_of(system), what, index).unit.c_str(); });
}

int32_t pb_system_kind(int32_t system) {
  return guarded([&] {
    const System& s = system_of(system);
    return s.events == 0 && s.model->linear() ? PB_KIND_LINEAR : PB_KIND_ODE;  // a hybrid one is never linear
  });
}

int32_t pb_system_parameters(int32_t system, double* p) {
  return guarded([&] {
    const System& s = system_of(system);
    if (!s.parameter_values.empty()) require(p, "p");
    std::ranges::copy(s.parameter_values, p);
    return PB_OK;
  });
}

int32_t pb_system_start(int32_t system, double* x0) {
  return guarded([&] {
    const System& s = system_of(system);
    if (!s.states.empty()) require(x0, "x0");
    std::ranges::copy(s.model->x(), x0);
    return PB_OK;
  });
}

int32_t pb_system_matrices(int32_t system, double* A, double* B, double* C, double* D) {
  return guarded([&] {
    const System& s = system_of(system);
    if (s.events > 0) throw Refused{PB_E_UNSUPPORTED, s.type + " has events: a hybrid system has no matrices"};
    const auto lin = s.model->linear();
    if (!lin) throw Refused{PB_E_ARGUMENT, s.type + " isn't linear"};
    const std::size_t n = s.states.size(), m = s.inputs.size(), p = s.outputs.size();
    if (lin->states != n || lin->A.size() != n * n || lin->B.size() != n * m || lin->C.size() != p * n ||
        lin->D.size() != p * m)
      throw Refused{PB_E_FAILED, s.type + "'s matrices don't fit its " + tk::integer_text(n) + " states, " +
                                     tk::integer_text(m) + " inputs and " + tk::integer_text(p) + " outputs"};
    for (const auto& [from, to, what] :
         {std::tuple{&lin->A, A, "A"}, {&lin->B, B, "B"}, {&lin->C, C, "C"}, {&lin->D, D, "D"}}) {
      if (!from->empty()) require(to, what);
      std::ranges::copy(*from, to);
    }
    return PB_OK;
  });
}

int32_t pb_system_f(int32_t system, double t, const double* x, const double* u, double* dx) {
  return guarded([&] {
    const System& s = system_of(system);
    if (s.numeric) {  // into dx, no vector or map made (#258)
      const auto xs = numbers_of_state(s, x);
      const auto us = numbers_in(s, u);
      if (!s.states.empty()) require(dx, "dx");
      s.numeric->derivatives_into(t, xs, us, {dx, s.states.size()});
      return PB_OK;
    }
    const auto d = s.model->derivatives(t, state_of(s, x), inputs_of(s, u));
    if (d.size() != s.states.size())
      throw Refused{PB_E_FAILED, s.type + " gave " + tk::integer_text(d.size()) + " derivatives for " +
                                     tk::integer_text(s.states.size()) + " states"};
    if (!d.empty()) require(dx, "dx");
    std::ranges::copy(d, dx);
    return PB_OK;
  });
}

int32_t pb_system_g(int32_t system, double t, const double* x, const double* u, double* y) {
  return guarded([&] {
    const System& s = system_of(system);
    // as a run gives them: the inputs only with feedthrough
    if (s.numeric) {  // into y (#258)
      const auto xs = numbers_of_state(s, x);
      const std::vector<double> zeros(s.numeric->feedthrough() ? 0 : s.inputs.size(), 0.0);
      const auto us = s.numeric->feedthrough() ? numbers_in(s, u) : std::span<const double>(zeros);
      if (!s.outputs.empty()) require(y, "y");
      std::fill_n(y, s.outputs.size(), 0.0);
      s.numeric->outputs_into(t, xs, us, {y, s.outputs.size()});
      return PB_OK;
    }
    const auto out = s.model->outputs(t, state_of(s, x), s.model->feedthrough() ? inputs_of(s, u) : tk::Values{});
    write_outputs(s.outputs, out, y);
    return PB_OK;
  });
}

int32_t pb_system_discrete(int32_t system, double* d) {
  return guarded([&] {
    const System& s = system_of(system);
    if (!s.discrete.empty()) require(d, "d");
    const auto& now = s.model->d();
    if (now.size() != s.discrete.size())  // never past the host's PB_DISCRETE values (pb_system_event keeps the size)
      throw Refused{PB_E_FAILED, s.type + " holds " + tk::integer_text(now.size()) + " discrete states, not its " +
                                     tk::integer_text(s.discrete.size())};
    std::copy_n(now.begin(), s.discrete.size(), d);
    return PB_OK;
  });
}

int32_t pb_system_set_discrete(int32_t system, const double* d) {
  return guarded([&] {
    System& s = system_of(system);
    if (!s.discrete.empty()) require(d, "d");
    s.model->set_d(tk::solve::State(d, d + s.discrete.size()));
    return PB_OK;
  });
}

// Its event functions at (t, x, u): as many as it said when made, else PB_E_FAILED.
extern "C++" tk::solve::State events_of(const System& s, double t, const tk::solve::State& x, const tk::Values& in) {
  auto g = s.model->events(t, x, in);
  if (g.size() != s.events)
    throw Refused{PB_E_FAILED, s.type + " gave " + tk::integer_text(g.size()) + " event functions, not its " +
                                   tk::integer_text(s.events)};
  return g;
}

int32_t pb_system_events(int32_t system, double t, const double* x, const double* u, double* g) {
  return guarded([&] {
    const System& s = system_of(system);
    if (s.numeric) {  // into g (#258); u always: an event may read it
      const auto xs = numbers_of_state(s, x);
      const auto us = numbers_in(s, u);
      if (s.events > 0) require(g, "g");
      std::fill_n(g, s.events, 0.0);
      s.numeric->events_into(t, xs, us, {g, s.events});
      return PB_OK;
    }
    const auto out = events_of(s, t, state_of(s, x), inputs_of(s, u));  // u always: an event may read it
    if (!out.empty()) require(g, "g");
    std::ranges::copy(out, g);
    return PB_OK;
  });
}

int32_t pb_system_event(int32_t system, int32_t which, double t, double* x, const double* u) {
  return guarded([&] {
    System& s = system_of(system);
    if (which < 0 || static_cast<std::size_t>(which) >= s.events)
      throw Refused{PB_E_ARGUMENT,
                    "event " + tk::integer_text(which) + " out of range: there are " + tk::integer_text(s.events)};
    auto state = state_of(s, x);
    const auto in = s.numeric ? tk::Values{} : inputs_of(s, u);
    const auto us = s.numeric ? numbers_in(s, u) : std::span<const double>{};
    tk::solve::State before = s.model->d();
    // A failed event leaves things as they were: x untouched (written back only below), d put back whatever
    // the event did to it, its size included, so pb_system_discrete keeps to PB_DISCRETE values.
    const auto failed = [&](const std::string& why) {
      s.model->restore_d(std::move(before));
      return Refused{PB_E_FAILED, s.type + "'s event " + tk::integer_text(which) + " failed: " + why};
    };
    try {
      if (s.numeric) s.numeric->take_event(static_cast<std::size_t>(which), t, state, us);
      else s.model->on_event(static_cast<std::size_t>(which), t, state, in);
      if (state.size() != s.states.size())
        throw std::runtime_error("its event left " + tk::integer_text(state.size()) + " states for " +
                                 tk::integer_text(s.states.size()));
      if (s.model->d().size() != s.discrete.size())
        throw std::runtime_error("its event left " + tk::integer_text(s.model->d().size()) + " discrete states for " +
                                 tk::integer_text(s.discrete.size()));
    } catch (const std::exception& e) {
      throw failed(e.what());
    } catch (...) {
      throw failed("an exception that is not a std::exception");
    }
    std::ranges::copy(state, x);
    return PB_OK;
  });
}

int32_t pb_run_flow(const char* graph, size_t graph_size, const char* station_json, size_t station_size,
                    const char* variables, size_t variables_size, const char* settings, size_t settings_size) {
  return guarded([&] {
    auto r = std::make_unique<RunState>();
    r->spec = opened();
    r->graph = parsed(graph, graph_size, "graph");
    r->station = parsed(station_json, station_size, "station");
    r->variables = parsed(variables, variables_size, "variables");
    r->settings = parsed(settings, settings_size, "settings");
    r->handle = next_handle();
    r->start();
    if (r->run->unsupported()) throw Refused{PB_E_UNSUPPORTED, r->error};
    const int32_t handle = r->handle;
    runs().emplace(handle, std::move(r));
    return handle;
  });
}

int32_t pb_run_system(int32_t system, const char* settings, size_t settings_size) {
  return guarded([&] {
    const System& s = system_of(system);
    auto r = std::make_unique<RunState>();
    r->system = system;
    r->settings = parsed(settings, settings_size, "settings");
    r->inputs.resize(s.inputs.size());
    r->handle = next_handle();
    const int32_t handle = r->handle;
    runs().emplace(handle, std::move(r));
    return handle;
  });
}

int32_t pb_run_data(int32_t run, const char* node, size_t node_size, const double* times, const double* values,
                    uint32_t rows, uint32_t columns, int32_t interpolation) {
  return guarded([&] {
    RunState& r = run_of(run);
    if (r.system != 0 || !r.run) throw Refused{PB_E_ARGUMENT, "only a pb_run_flow run takes block data"};
    if (r.stepped) throw Refused{PB_E_STATE, "give a flow its data before its first step"};
    if (!r.run->status().empty()) throw Refused{PB_E_FAILED, r.error};
    std::string id;
    tk::SeriesData data = copy_series_data(node, node_size, times, values, rows, columns, interpolation, id);
    try {
      r.run->run()->set_series_data(id, columns, std::move(data));
    } catch (const std::out_of_range& e) {
      throw Refused{PB_E_NOT_FOUND, e.what()};
    } catch (const std::invalid_argument& e) {
      throw Refused{PB_E_ARGUMENT, e.what()};
    }
    return PB_OK;
  });
}

int32_t pb_run_table(int32_t run, int32_t input, const double* times, const double* values, uint32_t rows,
                     int32_t interpolation) {
  return guarded([&] {
    Input& in = input_to_give(run, input);
    if (interpolation != PB_TABLE_LINEAR && interpolation != PB_TABLE_HOLD)
      throw Refused{PB_E_ARGUMENT, "interpolation: PB_TABLE_LINEAR or PB_TABLE_HOLD"};
    if (rows == 0) throw Refused{PB_E_ARGUMENT, "a table has a row at least"};
    require(times, "times");
    require(values, "values");
    for (uint32_t i = 1; i < rows; ++i)
      if (!(times[i] > times[i - 1]))  // nan-ok: a NaN time is refused as not increasing
        throw Refused{PB_E_ARGUMENT, "a table's times increase: row " + tk::integer_text(i) + " doesn't"};
    in = {.kind = Input::Kind::Table,
          .times = {times, times + rows},
          .values = {values, values + rows},
          .interpolation = interpolation};
    return PB_OK;
  });
}

int32_t pb_run_callback(int32_t run, int32_t input) {
  return guarded([&] {
    input_to_give(run, input) = {
        .kind = Input::Kind::Callback, .times = {}, .values = {}, .interpolation = PB_TABLE_LINEAR};
    return PB_OK;
  });
}

int32_t pb_run_step(int32_t run, double* y, double* t) {
  return guarded([&] {
    RunState& r = run_of(run);
    if (!r.run) {
      build_system_run(r);
      r.start();
      if (r.run->unsupported()) throw Refused{PB_E_UNSUPPORTED, r.error};
      // the outputs the pass gave, before the solver's minor steps overwrite them
      r.outputs = system_of(r.system).outputs;
      r.y.assign(r.outputs.size(), 0.0);
      if (!r.outputs.empty())
        r.run->on_pass([&r](Run& stepped) {
          write_outputs(r.outputs, stepped.outputs_of(stepped.graph().nodes.at(kSystemNode)), r.y.data());
        });
    }
    if (r.stepped && !r.run->status().empty())
      throw Refused{PB_E_STATE, "the run has finished (" + r.run->status() + ")"};
    if (!r.run->status().empty()) {  // failed as it started: a bad graph, station or settings
      r.stepped = true;
      throw Refused{PB_E_FAILED, r.error};
    }
    r.stepped = true;
    const double at = r.run->t();
    const bool more = r.run->step();
    if (r.run->status() == "failed") throw Refused{PB_E_FAILED, r.error};
    if (t) *t = at;
    if (r.system != 0 && y) std::ranges::copy(r.y, y);
    return more ? PB_OK : PB_DONE;
  });
}

int32_t pb_run_records(int32_t run) {
  return guarded([&] { return run_of(run).hand_out(); });
}

const pb_record* pb_run_record_data(int32_t run) {
  const pb_record* out = nullptr;
  guarded([&] {
    out = run_of(run).records.data();
    return PB_OK;
  });
  return out;
}

const double* pb_run_values(int32_t run) {
  const double* out = nullptr;
  guarded([&] {
    out = run_of(run).values.data();
    return PB_OK;
  });
  return out;
}

const char* pb_run_text(int32_t run) {
  return guarded_text([&] { return run_of(run).text.c_str(); });
}

const char* pb_run_name(int32_t run, uint32_t index) {
  return guarded_text([&] {
    const RunState& r = run_of(run);
    if (index >= r.names.size()) throw Refused{PB_E_ARGUMENT, "no name " + tk::integer_text(index)};
    return r.names[index].c_str();
  });
}

const char* pb_run_messages(int32_t run) {
  return guarded_text([&] {
    RunState& r = run_of(run);
    r.messages = std::exchange(r.pending_messages, {});
    return r.messages.c_str();
  });
}

int32_t pb_run_free(int32_t run) {
  return guarded([&] {
    run_of(run);
    runs().erase(run);
    return PB_OK;
  });
}

void pb_set_host_input(pb_host_input_fn fn, void* user) {
  host_fn = fn;
  host_user = user;
}

void pb_set_page_host(pb_host_emit_fn emit, pb_host_records_fn records, pb_host_poll_fn poll, void* user) {
  page_emit = emit;
  page_records = records;
  page_poll = poll;
  page_user = user;
}

// ---- The Station page (ABI 2, paperboat#301) ----

int32_t pb_page_new(const char* psf, size_t psf_size, const char* run, size_t run_size) {
  return guarded([&] {
    auto p = std::make_unique<PageState>();
    p->spec = opened();
    p->spec.initial_psf = parsed(psf, psf_size, "psf");
    if (const json overrides = parsed(run, run_size, "run"); !overrides.is_null()) {
      try {
        p->spec.run = with_overrides(p->spec.run, overrides);
      } catch (const std::exception& e) {
        throw Refused{PB_E_ARGUMENT, std::string("run: ") + e.what()};
      }
    }
    p->page = native_page(p->spec);  // after spec has its place: the page keeps a reference
    const int32_t handle = next_handle();
    pages().emplace(handle, std::move(p));
    return handle;
  });
}

int32_t pb_page_free(int32_t page) {
  return guarded([&] {
    page_of(page);
    pages().erase(page);
    return PB_OK;
  });
}

const char* pb_page_info(int32_t page) {
  return guarded_text([&] {
    PageState& p = page_of(page);
    const PageInfo& i = p.page->info();
    json run = settings_json(i.run);
    run["mode"] = i.run.mode == RunSettings::Mode::Once ? "once" : "clock";
    return answer(p, {{"engine", i.engine},
                      {"domain", i.domain},
                      {"station_page", i.station_page},
                      {"run", std::move(run)},
                      {"missing_imports", i.missing_imports},
                      {"station", i.station},
                      {"variables", i.variables}});
  });
}

const char* pb_page_hello(int32_t page) {
  return guarded_text([&] {
    PageState& p = page_of(page);
    const PageHello h = p.page->hello();
    return answer(p,
                  {{"station_view", h.station_view}, {"flows", h.flows}, {"catalog", h.catalog}, {"graph", h.graph}});
  });
}

const char* pb_page_show(int32_t page, const char* station, size_t station_size, const char* variables,
                         size_t variables_size, int32_t report) {
  return guarded_text([&] {
    PageState& p = page_of(page);
    const json st = parsed(station, station_size, "station"), vars = parsed(variables, variables_size, "variables");
    try {
      return answer(p, {{"messages", p.page->show(st, vars.is_null() ? json::array() : vars, report != 0)}});
    } catch (const PageError& e) {
      return answer(p, page_error(e));
    }
  });
}

const char* pb_page_values(int32_t page, const char* variables, size_t variables_size) {
  return guarded_text([&] {
    PageState& p = page_of(page);
    const json vars = parsed(variables, variables_size, "variables");
    try {
      return answer(p, {{"values", p.page->values(vars.is_null() ? json::array() : vars)}});
    } catch (const PageError& e) {
      return answer(p, page_error(e));
    }
  });
}

const char* pb_page_analyse(int32_t page, const char* request, size_t request_size, const char* station,
                            size_t station_size, const char* variables, size_t variables_size) {
  return guarded_text([&] {
    PageState& p = page_of(page);
    return answer(p, p.page->analyse(parsed(request, request_size, "request"), parsed(station, station_size, "station"),
                                     parsed(variables, variables_size, "variables")));
  });
}

const char* pb_page_flow_start(int32_t page, const char* psf, size_t psf_size) {
  return guarded_text([&] {
    PageState& p = page_of(page);
    try {
      FlowStart f = p.page->flow_start(parsed(psf, psf_size, "psf"));
      return answer(p, {{"graph", std::move(f.graph)},
                        {"station", std::move(f.station)},
                        {"variables", std::move(f.variables)},
                        {"run", std::move(f.run)},
                        {"misfits", std::move(f.misfits)}});
    } catch (const std::invalid_argument& e) {
      return answer(p, {{"error", e.what()}});
    }
  });
}

int32_t pb_page_data(int32_t page, const char* node, size_t node_size, const double* times, const double* values,
                     uint32_t rows, uint32_t columns, int32_t interpolation) {
  return guarded([&] {
    PageState& p = page_of(page);
    try {
      std::string id;
      tk::SeriesData samples = copy_series_data(node, node_size, times, values, rows, columns, interpolation, id);
      const auto existing = std::ranges::find(p.series, id, &SeriesInput::node);
      SeriesInput input{.node = std::move(id), .columns = columns, .samples = std::move(samples)};
      if (existing == p.series.end()) p.series.push_back(std::move(input));
      else *existing = std::move(input);
      return PB_OK;
    } catch (...) {
      p.series.clear();
      throw;
    }
  });
}

int32_t pb_page_data_discard(int32_t page) {
  return guarded([&] {
    page_of(page).series.clear();
    return PB_OK;
  });
}

int32_t pb_page_run(int32_t page, const char* id, size_t id_size, const char* graph, size_t graph_size,
                    const char* station, size_t station_size, const char* variables, size_t variables_size,
                    const char* settings, size_t settings_size, int32_t paced) {
  return guarded([&] {
    PageState& p = page_of(page);
    std::vector<SeriesInput> series = std::exchange(p.series, {});
    if (id_size > 0) require(id, "id");
    const std::string run_id(id ? id : "", id_size);
    const json g = parsed(graph, graph_size, "graph"), st = parsed(station, station_size, "station"),
               vars = parsed(variables, variables_size, "variables"), set = parsed(settings, settings_size, "settings");
    // The run's handle for its host's calls, and its record buffers (pb_run_record_data and the rest read them)
    auto state = std::make_unique<RunState>();
    RunState& r = *state;
    r.handle = next_handle();
    runs().emplace(r.handle, std::move(state));
    struct Forget {
      int32_t handle;
      ~Forget() { runs().erase(handle); }
    } forget{r.handle};
    std::stop_source stop;
    const auto poll = [&] {
      if (page_poll && page_poll(page_user, r.handle) != 0) stop.request_stop();
    };
    const LiveRun live{.keys = [&] { return poll(), r.keys; },
                       .tune = [&] { return poll(), std::exchange(r.tuned, std::nullopt); },
                       .speed = [&] { return poll(), std::exchange(r.speed, std::nullopt); },
                       .paced = paced != 0};
    const Emit emit = [&](const json& m) {
      if (m.value("type", "") == "log" && m.value("level", "") == "error") r.error = m.value("text", "");
      if (!page_emit) return;
      const std::string text = m.dump();
      page_emit(page_user, r.handle, text.data(), text.size());
    };
    const Records records = [&](std::span<const Sample> samples) {
      r.take(samples);
      const int32_t count = r.hand_out();
      if (page_records && count > 0) page_records(page_user, r.handle, count);
    };
    const std::string status =
        p.page->run_with_data(run_id, g, st, vars, set, emit, records, live, stop.get_token(), std::move(series));
    if (status == "done") return PB_OK;
    if (status == "cancelled") return PB_CANCELLED;
    throw Refused{PB_E_FAILED, r.error.empty() ? "the run " + status : r.error};
  });
}

int32_t pb_page_keys(int32_t run, const char* keys, size_t keys_size) {
  return guarded([&] {
    RunState& r = run_of(run);
    const json list = parsed(keys, keys_size, "keys");
    tk::KeySet down;
    if (!list.is_null()) {
      if (!list.is_array()) throw Refused{PB_E_ARGUMENT, "keys: a list of key codes"};
      for (const auto& k : list) {
        if (!k.is_string()) throw Refused{PB_E_ARGUMENT, "keys: a list of key codes"};
        down.insert(k.get<std::string>());
      }
    }
    r.keys = std::move(down);
    return PB_OK;
  });
}

int32_t pb_page_tune(int32_t run, const char* variables, size_t variables_size) {
  return guarded([&] {
    RunState& r = run_of(run);
    r.tuned = parsed(variables, variables_size, "variables");
    return PB_OK;
  });
}

int32_t pb_page_speed(int32_t run, double speed) {
  return guarded([&] {
    RunState& r = run_of(run);
    try {
      r.speed = checked_speed(speed);
    } catch (const std::invalid_argument& e) {
      throw Refused{PB_E_ARGUMENT, e.what()};
    }
    return PB_OK;
  });
}

}  // extern "C"
