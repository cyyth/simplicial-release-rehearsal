// The station module's test host (#256): loads a station.wasm in Wasmtime through its C API, as Simplicial's
// station host (paperboat#301) and JulixBase.jl will, and drives the station ABI (paperboat/system.h): a system's
// names, f and g, a flow run, a system run fed a table and one fed this host's callback, and the Station page's
// calls (ABI 2): a page's run through paperboat_host.emit, .records and .poll, stopped when the host says. The module
// computes every number; this host only compares bits.
//
// usage: module_host <station.wasm> <descriptor.toml>   (the test station: engine/tests/module-station)
//        module_host --starter <station.wasm> <descriptor.toml>   any station: its starter run on the page, to the end
//          (scripts/test_wasm_toolkits.sh: a station that links optional toolkits, paperboat#392), its records counted
//          and digested
#include <wasi.h>
#include <wasm.h>
#include <wasmtime.h>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <algorithm>
#include <cctype>
#include <cstring>
#include <string_view>
#include <fstream>
#include <initializer_list>
#include <iterator>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

#include "paperboat/system.h"

namespace {

int failures = 0;

#define EXPECT(cond)                                                          \
  do {                                                                        \
    if (!(cond)) {                                                            \
      ++failures;                                                             \
      std::fprintf(stderr, "%s:%d: failed: %s\n", __FILE__, __LINE__, #cond); \
    }                                                                         \
  } while (0)

std::string read_file(const char* path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) throw std::runtime_error(std::string("can't read ") + path);
  return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

std::string message_of(wasmtime_error_t* error, wasm_trap_t* trap) {
  wasm_byte_vec_t text;
  if (error) {
    wasmtime_error_message(error, &text);
    wasmtime_error_delete(error);
  } else {
    wasm_trap_message(trap, &text);
    wasm_trap_delete(trap);
  }
  std::string out(text.data, text.size);
  wasm_byte_vec_delete(&text);
  return out;
}

void check(wasmtime_error_t* error, const char* what) {
  if (error) throw std::runtime_error(std::string(what) + ": " + message_of(error, nullptr));
}

bool same_bits(double a, double b) { return std::memcmp(&a, &b, sizeof a) == 0; }

// The host's u(t) (paperboat_host.input): 2·t + the input's index, and how often the module asked.
int callbacks = 0;
wasm_trap_t* host_input(void*, wasmtime_caller_t*, const wasmtime_val_t* args, size_t, wasmtime_val_t* results,
                        size_t) {
  ++callbacks;
  results[0].kind = WASMTIME_F64;
  results[0].of.f64 = 2 * args[2].of.f64 + args[1].of.i32;
  return nullptr;
}

class Module;

// The Station page's host (ABI 2): a page run's messages, its scope's records and its polls, as the module gave them.
struct PageHost {
  bool any = false;  // a starter's run (--starter): records of any node, counted and digested, not the scope's levels
  size_t records = 0;
  uint64_t digest = 1469598103934665603ULL;  // FNV-1a over each record's node name, time and values
  std::vector<std::pair<std::string, double>>
      last;  // each node's last number (its first value), in the order first seen
  std::vector<std::string> messages;
  std::vector<double> levels, times;
  int polls = 0;
  int stop_after = 0;  // > 0: the poll that stops the run
  int32_t keys_answer = PB_E_STATE;  // what pb_page_keys said, called back into the module during a poll
};
PageHost page_host;

wasm_trap_t* host_emit(void* env, wasmtime_caller_t* caller, const wasmtime_val_t* args, size_t, wasmtime_val_t*,
                       size_t);
wasm_trap_t* host_records(void* env, wasmtime_caller_t* caller, const wasmtime_val_t* args, size_t, wasmtime_val_t*,
                          size_t);
wasm_trap_t* host_poll(void* env, wasmtime_caller_t* caller, const wasmtime_val_t* args, size_t,
                       wasmtime_val_t* results, size_t);

// A station module, instantiated: its exports by name, its memory.
class Module {
 public:
  explicit Module(const std::string& bytes) {
    wasm_config_t* config = wasm_config_new();
    // The station host's settings (the hub note's): exceptions in the new encoding, no relaxed SIMD, no threads,
    // and Wasmtime's NaN canonicalisation off (its default): the module never reads a NaN's bits.
    wasmtime_config_wasm_exceptions_set(config, true);
    wasmtime_config_wasm_relaxed_simd_set(config, false);
    wasmtime_config_wasm_threads_set(config, false);
    engine_ = wasm_engine_new_with_config(config);
    store_ = wasmtime_store_new(engine_, nullptr, nullptr);
    context_ = wasmtime_store_context(store_);
    check(wasmtime_module_new(engine_, reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size(), &module_),
          "compile");
    // WASI with nothing in it but stderr: no files, no environment, no arguments
    wasi_config_t* wasi = wasi_config_new();
    wasi_config_inherit_stderr(wasi);
    check(wasmtime_context_set_wasi(context_, wasi), "wasi");
    linker_ = wasmtime_linker_new(engine_);
    check(wasmtime_linker_define_wasi(linker_), "define wasi");
    wasm_functype_t* input = wasm_functype_new_3_1(wasm_valtype_new_i32(), wasm_valtype_new_i32(),
                                                   wasm_valtype_new_f64(), wasm_valtype_new_f64());
    check(wasmtime_linker_define_func(linker_, "paperboat_host", 14, "input", 5, input, host_input, nullptr, nullptr),
          "define input");
    wasm_functype_delete(input);
    // ABI 2: emit(run, text, size), records(run, count), poll(run) -> stop
    wasm_functype_t* emit =
        wasm_functype_new_3_0(wasm_valtype_new_i32(), wasm_valtype_new_i32(), wasm_valtype_new_i32());
    check(wasmtime_linker_define_func(linker_, "paperboat_host", 14, "emit", 4, emit, host_emit, this, nullptr),
          "define emit");
    wasm_functype_delete(emit);
    wasm_functype_t* records = wasm_functype_new_2_0(wasm_valtype_new_i32(), wasm_valtype_new_i32());
    check(
        wasmtime_linker_define_func(linker_, "paperboat_host", 14, "records", 7, records, host_records, this, nullptr),
        "define records");
    wasm_functype_delete(records);
    wasm_functype_t* poll = wasm_functype_new_1_1(wasm_valtype_new_i32(), wasm_valtype_new_i32());
    check(wasmtime_linker_define_func(linker_, "paperboat_host", 14, "poll", 4, poll, host_poll, this, nullptr),
          "define poll");
    wasm_functype_delete(poll);
    wasm_trap_t* trap = nullptr;
    check(wasmtime_linker_instantiate(linker_, context_, module_, &instance_, &trap), "instantiate");
    if (trap) throw std::runtime_error("instantiate: " + message_of(nullptr, trap));
    wasmtime_extern_t memory;
    if (!wasmtime_instance_export_get(context_, &instance_, "memory", 6, &memory) ||
        memory.kind != WASMTIME_EXTERN_MEMORY)
      throw std::runtime_error("no memory export");
    memory_ = memory.of.memory;
    call("_initialize", {});  // a reactor: its constructors, the station ABI's entry among them
  }
  ~Module() {
    wasmtime_linker_delete(linker_);
    wasmtime_module_delete(module_);
    wasmtime_store_delete(store_);
    wasm_engine_delete(engine_);
  }
  Module(const Module&) = delete;
  Module& operator=(const Module&) = delete;

  std::optional<wasmtime_val_t> call(const char* name, std::initializer_list<wasmtime_val_t> args) {
    wasmtime_extern_t f;
    if (!wasmtime_instance_export_get(context_, &instance_, name, std::strlen(name), &f) ||
        f.kind != WASMTIME_EXTERN_FUNC)
      throw std::runtime_error(std::string("no export ") + name);
    wasm_functype_t* type = wasmtime_func_type(context_, &f.of.func);
    const size_t n = wasm_functype_results(type)->size;
    wasm_functype_delete(type);
    wasmtime_val_t result{};
    wasm_trap_t* trap = nullptr;
    check(wasmtime_func_call(context_, &f.of.func, args.begin(), args.size(), &result, n, &trap), name);
    if (trap) throw std::runtime_error(std::string(name) + " trapped: " + message_of(nullptr, trap));
    if (n == 0) return std::nullopt;
    return result;
  }
  int32_t i32(const char* name, std::initializer_list<wasmtime_val_t> args) { return call(name, args)->of.i32; }

  // A host function's caller: calls into the module go through its context while the host function runs.
  struct Inside {
    Module& m;
    wasmtime_context_t* outer;
    Inside(Module& module, wasmtime_caller_t* caller) : m(module), outer(module.context_) {
      m.context_ = wasmtime_caller_context(caller);
    }
    ~Inside() { m.context_ = outer; }
  };

  uint8_t* data() { return wasmtime_memory_data(context_, &memory_); }
  size_t size() { return wasmtime_memory_data_size(context_, &memory_); }
  // Bytes into the module's memory (pb_alloc): their address there.
  int32_t put(const void* bytes, size_t size) {
    const int32_t at = i32("pb_alloc", {I(static_cast<int32_t>(size))});
    if (at == 0) throw std::runtime_error("pb_alloc failed");
    std::memcpy(data() + at, bytes, size);
    return at;
  }
  int32_t put(const std::string& text) { return put(text.data(), text.size()); }
  int32_t put(const std::vector<double>& v) { return put(v.data(), v.size() * sizeof(double)); }
  int32_t room(size_t doubles) { return put(std::vector<double>(doubles, 0.0)); }
  void free(int32_t at) { call("pb_free", {I(at)}); }
  std::string text(int32_t at) {
    return at == 0 ? std::string("(null)") : std::string(reinterpret_cast<const char*>(data() + at));
  }
  double f64(int32_t at, size_t i = 0) {
    double v;
    std::memcpy(&v, data() + at + i * sizeof(double), sizeof v);
    return v;
  }
  pb_record record(int32_t at, size_t i) {
    pb_record r;
    std::memcpy(&r, data() + at + i * sizeof(pb_record), sizeof r);
    return r;
  }
  std::string error() { return text(i32("pb_error", {})); }

  static wasmtime_val_t I(int32_t v) {
    wasmtime_val_t x;
    x.kind = WASMTIME_I32;
    x.of.i32 = v;
    return x;
  }
  static wasmtime_val_t F(double v) {
    wasmtime_val_t x;
    x.kind = WASMTIME_F64;
    x.of.f64 = v;
    return x;
  }

 private:
  wasm_engine_t* engine_ = nullptr;
  wasmtime_store_t* store_ = nullptr;
  wasmtime_context_t* context_ = nullptr;
  wasmtime_module_t* module_ = nullptr;
  wasmtime_linker_t* linker_ = nullptr;
  wasmtime_instance_t instance_{};
  wasmtime_memory_t memory_{};
};

using M = Module;

wasm_trap_t* host_emit(void* env, wasmtime_caller_t* caller, const wasmtime_val_t* args, size_t, wasmtime_val_t*,
                       size_t) {
  Module& m = *static_cast<Module*>(env);
  const Module::Inside inside(m, caller);
  page_host.messages.emplace_back(reinterpret_cast<const char*>(m.data() + args[1].of.i32),
                                  static_cast<size_t>(args[2].of.i32));
  return nullptr;
}

wasm_trap_t* host_records(void* env, wasmtime_caller_t* caller, const wasmtime_val_t* args, size_t, wasmtime_val_t*,
                          size_t) {
  Module& m = *static_cast<Module*>(env);
  const Module::Inside inside(m, caller);
  const int32_t run = args[0].of.i32, n = args[1].of.i32;
  const int32_t records = m.i32("pb_run_record_data", {M::I(run)}), values = m.i32("pb_run_values", {M::I(run)});
  for (int32_t i = 0; i < n; ++i) {
    const pb_record rec = m.record(records, static_cast<size_t>(i));
    if (page_host.any) {
      const auto mix = [](const void* bytes, size_t size) {
        for (size_t k = 0; k < size; ++k)
          page_host.digest = (page_host.digest ^ static_cast<const uint8_t*>(bytes)[k]) * 1099511628211ULL;
      };
      const std::string node = m.text(m.i32("pb_run_name", {M::I(run), M::I(static_cast<int32_t>(rec.node))}));
      mix(node.data(), node.size() + 1);
      mix(&rec.t, sizeof rec.t);
      if (rec.kind == PB_RECORD_NUMBER)
        for (uint32_t k = 0; k < rec.count; ++k) {
          const double v = m.f64(values, rec.first + k);
          mix(&v, sizeof v);
          if (k == 0) {
            auto at = std::find_if(page_host.last.begin(), page_host.last.end(),
                                   [&](const auto& e) { return e.first == node; });
            if (at == page_host.last.end()) page_host.last.emplace_back(node, v);
            else at->second = v;
          }
        }
      ++page_host.records;
      continue;
    }
    EXPECT(m.text(m.i32("pb_run_name", {M::I(run), M::I(static_cast<int32_t>(rec.node))})) == "scope");
    EXPECT(rec.kind == PB_RECORD_NUMBER);
    page_host.levels.push_back(m.f64(values, rec.first));
    page_host.times.push_back(rec.t);
  }
  return nullptr;
}

wasm_trap_t* host_poll(void* env, wasmtime_caller_t* caller, const wasmtime_val_t* args, size_t,
                       wasmtime_val_t* results, size_t) {
  Module& m = *static_cast<Module*>(env);
  const Module::Inside inside(m, caller);
  ++page_host.polls;
  if (page_host.polls == 1) {  // the keys held down, given back into the module as the run asks
    const std::string keys = R"(["Space"])";
    const int32_t at = m.put(keys);
    page_host.keys_answer =
        m.i32("pb_page_keys", {M::I(args[0].of.i32), M::I(at), M::I(static_cast<int32_t>(keys.size()))});
    m.free(at);
  }
  results[0].kind = WASMTIME_I32;
  results[0].of.i32 = page_host.stop_after > 0 && page_host.polls >= page_host.stop_after ? 1 : 0;
  return nullptr;
}

int32_t system_new(Module& m, const std::string& type, const std::string& props) {
  const int32_t t = m.put(type), p = m.put(props);
  const int32_t s = m.i32("pb_system_new", {M::I(t), M::I(static_cast<int32_t>(type.size())), M::I(p),
                                            M::I(static_cast<int32_t>(props.size()))});
  m.free(t);
  m.free(p);
  return s;
}

// A system run fed a held table at `value` (or the host's callback), its outputs at each step: (t, y).
std::vector<std::pair<double, std::vector<double>>> system_run(Module& m, int32_t system, std::optional<double> value) {
  const int32_t r = m.i32("pb_run_system", {M::I(system), M::I(0), M::I(0)});
  EXPECT(r > 0);
  if (value) {
    const int32_t times = m.put(std::vector<double>{0.0}), values = m.put(std::vector<double>{*value});
    EXPECT(m.i32("pb_run_table", {M::I(r), M::I(0), M::I(times), M::I(values), M::I(1), M::I(PB_TABLE_HOLD)}) == PB_OK);
  } else {
    EXPECT(m.i32("pb_run_callback", {M::I(r), M::I(0)}) == PB_OK);
  }
  const int32_t y = m.room(3), t = m.room(1);
  std::vector<std::pair<double, std::vector<double>>> out;
  for (int32_t status = PB_OK; status == PB_OK;) {
    status = m.i32("pb_run_step", {M::I(r), M::I(y), M::I(t)});
    if (status < 0) {
      std::fprintf(stderr, "pb_run_step: %d: %s\n", status, m.error().c_str());
      ++failures;
      break;
    }
    out.push_back({m.f64(t), {m.f64(y, 0), m.f64(y, 1), m.f64(y, 2)}});
  }
  EXPECT(m.i32("pb_run_free", {M::I(r)}) == PB_OK);
  return out;
}

// The value of `key` in a JSON object's text, at its top level, as text (an object, array, string or scalar), or "".
std::string member(const std::string& json, const std::string& key) {
  int depth = 0;
  bool in_string = false;
  const std::string quoted = "\"" + key + "\"";
  for (size_t i = 0; i < json.size(); ++i) {
    const char c = json[i];
    if (in_string) {
      if (c == '\\') ++i;
      else if (c == '"') in_string = false;
      continue;
    }
    if (c == '{' || c == '[') ++depth;
    else if (c == '}' || c == ']') --depth;
    else if (c == '"') {
      if (depth == 1 && json.compare(i, quoted.size(), quoted) == 0) {
        size_t at = json.find_first_not_of(" \t\n\r", i + quoted.size());
        if (at == std::string::npos || json[at] != ':') {
          in_string = true;
          continue;
        }
        at = json.find_first_not_of(" \t\n\r", at + 1);
        size_t end = at;
        int d = 0;
        bool s = false;
        for (; end < json.size(); ++end) {
          const char e = json[end];
          if (s) {
            if (e == '\\') ++end;
            else if (e == '"') s = false;
            continue;
          }
          if (e == '"') s = true;
          else if (e == '{' || e == '[') ++d;
          else if (e == '}' || e == ']') {
            if (d == 0) break;
            --d;
          } else if (e == ',' && d == 0) break;
        }
        std::string v = json.substr(at, end - at);
        while (!v.empty() && std::isspace(static_cast<unsigned char>(v.back()))) v.pop_back();
        return v;
      }
      in_string = true;
    }
  }
  return "";
}

// --starter: the station's starter run on a page (its starter graph and station), to the end. Prints the run's
// records, their digest and how it ended; fails unless it is done with records.
int starter(const char* module_path, const char* descriptor_path) {
  Module m(read_file(module_path));
  const std::string descriptor = read_file(descriptor_path);
  const int32_t d = m.put(descriptor);
  if (m.i32("pb_open", {M::I(d), M::I(static_cast<int32_t>(descriptor.size()))}) != PB_OK)
    throw std::runtime_error("pb_open: " + m.error());
  const int32_t page = m.i32("pb_page_new", {M::I(0), M::I(0), M::I(0), M::I(0)});
  if (page <= 0) throw std::runtime_error("pb_page_new: " + m.error());
  const std::string info = m.text(m.i32("pb_page_info", {M::I(page)}));
  std::string station = member(info, "station"), variables = member(info, "variables");
  const std::string graph = member(m.text(m.i32("pb_page_hello", {M::I(page)})), "graph");
  if (graph.empty() || graph == "null") throw std::runtime_error("the station has no starter graph");
  if (station.empty() || station == "null") station = "{}";
  if (variables == "null") variables.clear();
  page_host = PageHost{};
  page_host.any = true;
  const std::string id = "starter";
  const int32_t pid = m.put(id), g = m.put(graph), st = m.put(station), v = variables.empty() ? 0 : m.put(variables);
  const int32_t ran = m.i32(
      "pb_page_run", {M::I(page), M::I(pid), M::I(static_cast<int32_t>(id.size())), M::I(g),
                      M::I(static_cast<int32_t>(graph.size())), M::I(st), M::I(static_cast<int32_t>(station.size())),
                      M::I(v), M::I(static_cast<int32_t>(variables.size())), M::I(0), M::I(0), M::I(0)});
  const std::string last = page_host.messages.empty() ? "(none)" : page_host.messages.back();
  std::printf("module_host: starter ran (%d): %zu records, digest %016llx; last message %s\n", ran, page_host.records,
              static_cast<unsigned long long>(page_host.digest), last.c_str());
  std::string last_json = "{";
  for (const auto& [node, v] : page_host.last) {
    char number[32];
    std::snprintf(number, sizeof number, "%.17g", v);
    last_json += (last_json.size() > 1 ? ", \"" : "\"") + node + "\": " + (std::isfinite(v) ? number : "null");
  }
  std::printf("module_host: last %s}\n", last_json.c_str());
  if (ran != PB_OK) throw std::runtime_error("pb_page_run: " + std::to_string(ran) + ": " + m.error());
  if (page_host.records == 0 || last.find("\"done\"") == std::string::npos)
    throw std::runtime_error("the starter didn't run to the end with records");
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  if (argc == 4 && std::string_view(argv[1]) == "--starter") {
    try {
      return starter(argv[2], argv[3]);
    } catch (const std::exception& e) {
      std::fprintf(stderr, "module_host: %s\n", e.what());
      return 1;
    }
  }
  if (argc != 3) {
    std::fprintf(stderr, "usage: %s <station.wasm> <descriptor.toml>\n", argv[0]);
    return 2;
  }
  try {
    Module m(read_file(argv[1]));
    EXPECT(m.i32("pb_abi", {}) == PB_SYSTEM_ABI);
    EXPECT(system_new(m, "tank", "") == PB_E_STATE);  // not open yet
    const std::string descriptor = read_file(argv[2]);
    const int32_t d = m.put(descriptor);
    const int32_t opened = m.i32("pb_open", {M::I(d), M::I(static_cast<int32_t>(descriptor.size()))});
    if (opened != PB_OK) throw std::runtime_error("pb_open: " + m.error());
    EXPECT(m.i32("pb_open", {M::I(d), M::I(static_cast<int32_t>(descriptor.size()))}) == PB_E_STATE);

    // a system: names, kind, matrices, start, f and g
    const int32_t s = system_new(m, "tank", R"({"x0": 0.2, "tau": 1, "d": 0.5})");
    if (s <= 0) throw std::runtime_error("pb_system_new: " + m.error());
    EXPECT(m.i32("pb_system_count", {M::I(s), M::I(PB_STATES)}) == 1);
    EXPECT(m.text(m.i32("pb_system_name", {M::I(s), M::I(PB_STATES), M::I(0)})) == "level");
    EXPECT(m.text(m.i32("pb_system_unit", {M::I(s), M::I(PB_STATES), M::I(0)})) == "m");
    EXPECT(m.i32("pb_system_count", {M::I(s), M::I(PB_OUTPUTS)}) == 3);
    EXPECT(m.text(m.i32("pb_system_name", {M::I(s), M::I(PB_OUTPUTS), M::I(1)})) == "y");
    EXPECT(m.text(m.i32("pb_system_name", {M::I(s), M::I(PB_PARAMETERS), M::I(1)})) == "tau");
    EXPECT(m.i32("pb_system_kind", {M::I(s)}) == PB_KIND_LINEAR);
    const int32_t A = m.room(1), B = m.room(1), C = m.room(3), D = m.room(3), x0 = m.room(1);
    EXPECT(m.i32("pb_system_matrices", {M::I(s), M::I(A), M::I(B), M::I(C), M::I(D)}) == PB_OK);
    EXPECT(m.f64(A) == -1.0 && m.f64(B) == 1.0 && m.f64(D, 1) == 0.5);
    EXPECT(m.i32("pb_system_start", {M::I(s), M::I(x0)}) == PB_OK);
    EXPECT(m.f64(x0) == 0.2);
    // f and g: one subtraction and division, one multiply and add, each correctly rounded: the same bits here
    volatile double x = 0.3, u = 0.9;  // not folded by this compiler
    const int32_t px = m.put(std::vector<double>{x}), pu = m.put(std::vector<double>{u}), dx = m.room(1), y = m.room(3);
    EXPECT(m.i32("pb_system_f", {M::I(s), M::F(0.1), M::I(px), M::I(pu), M::I(dx)}) == PB_OK);
    EXPECT(same_bits(m.f64(dx), (u - x) / 1.0));
    EXPECT(m.i32("pb_system_g", {M::I(s), M::F(0.1), M::I(px), M::I(pu), M::I(y)}) == PB_OK);
    const double product = 0.5 * u;
    EXPECT(same_bits(m.f64(y, 1), x + product));
    EXPECT(system_new(m, "no_such", "") == PB_E_NOT_FOUND);
    EXPECT(!m.error().empty());

    // the engine's own run: the station's starter (a Number of 0.7 into the tank, its level on a Scope), as a flow
    const std::string graph =
        R"({"nodes": [{"id": "one", "type": "constant", "params": {"value": 0.7}}, {"id": "tank-1", "type": "tank"},
      {"id": "scope", "type": "scope"}], "edges": [{"from": ["one", "y"], "to": ["tank-1", "u"]}, {"from": ["tank-1", "x"], "to": ["scope", "a"]}]})";
    const std::string station =
        R"({"objects": [{"id": "tank-1", "type": "tank", "props": {"x0": 0.2, "tau": 1, "d": 0.5}}]})";
    const int32_t g = m.put(graph), st = m.put(station);
    const int32_t r =
        m.i32("pb_run_flow", {M::I(g), M::I(static_cast<int32_t>(graph.size())), M::I(st),
                              M::I(static_cast<int32_t>(station.size())), M::I(0), M::I(0), M::I(0), M::I(0)});
    if (r <= 0) throw std::runtime_error("pb_run_flow: " + m.error());
    std::vector<double> levels, times;
    const int32_t t = m.room(1);
    // ABI 3 exports the data call. An ordinary block refuses it and the same flow still runs.
    EXPECT(m.i32("pb_run_data", {M::I(r), M::I(m.put("one")), M::I(3), M::I(t), M::I(t), M::I(1), M::I(1),
                                 M::I(PB_TABLE_LINEAR)}) == PB_E_ARGUMENT);
    for (int32_t status = PB_OK; status == PB_OK;) {
      status = m.i32("pb_run_step", {M::I(r), M::I(0), M::I(t)});
      if (status < 0) throw std::runtime_error("pb_run_step: " + m.error());
      const int32_t n = m.i32("pb_run_records", {M::I(r)});
      const int32_t records = m.i32("pb_run_record_data", {M::I(r)}), values = m.i32("pb_run_values", {M::I(r)});
      for (int32_t i = 0; i < n; ++i) {
        const pb_record rec = m.record(records, static_cast<size_t>(i));
        EXPECT(m.text(m.i32("pb_run_name", {M::I(r), M::I(static_cast<int32_t>(rec.node))})) == "scope");
        EXPECT(rec.kind == PB_RECORD_NUMBER);
        levels.push_back(m.f64(values, rec.first));
        times.push_back(rec.t);
      }
    }
    const std::string messages = m.text(m.i32("pb_run_messages", {M::I(r)}));
    EXPECT(messages.find("\"run.finished\"") != std::string::npos);
    EXPECT(messages.find("\"done\"") != std::string::npos);
    EXPECT(levels.size() == 101);

    // the same system fed a held table of 0.7: its level is the flow's, bit for bit, and y is g at each step
    const auto steps = system_run(m, s, 0.7);
    EXPECT(steps.size() == levels.size());
    for (size_t i = 0; i < steps.size() && i < levels.size(); ++i) {
      // a record's time is the run clock rounded to the nanosecond, as the protocol's samples are; a step's is the clock
      if (!same_bits(steps[i].second[0], levels[i]) || !same_bits(std::round(steps[i].first * 1e9) / 1e9, times[i])) {
        std::fprintf(stderr, "step %zu: the system run's level %.17g at %.17g, the flow's %.17g at %.17g\n", i,
                     steps[i].second[0], steps[i].first, levels[i], times[i]);
        ++failures;
        break;
      }
      const int32_t sx = m.put(std::vector<double>{steps[i].second[0]}),
                    su = m.put(std::vector<double>{steps[i].second[2]});
      EXPECT(m.i32("pb_system_g", {M::I(s), M::F(steps[i].first), M::I(sx), M::I(su), M::I(y)}) == PB_OK);
      EXPECT(same_bits(m.f64(y, 1), steps[i].second[1]));
      m.free(sx);
      m.free(su);
    }

    // fed the host's callback: u is this host's 2·t, as it gave it
    const auto fed = system_run(m, s, std::nullopt);
    EXPECT(callbacks > 0);
    EXPECT(fed.size() == 101);
    for (const auto& [at, out] : fed) EXPECT(same_bits(out[2], 2 * at));

    // ABI 2, the Station page: a page over the open station, its handshake, and the same flow as a page's run, its
    // records through paperboat_host.records: the flow's levels, bit for bit
    const int32_t page = m.i32("pb_page_new", {M::I(0), M::I(0), M::I(0), M::I(0)});
    if (page <= 0) throw std::runtime_error("pb_page_new: " + m.error());
    EXPECT(m.text(m.i32("pb_page_hello", {M::I(page)})).find("\"catalog\"") != std::string::npos);
    EXPECT(m.text(m.i32("pb_page_info", {M::I(page)})).find("\"mode\":\"clock\"") != std::string::npos);
    const std::string id = "run-page";
    const int32_t pid = m.put(id);
    const auto page_run = [&] {
      return m.i32("pb_page_run",
                   {M::I(page), M::I(pid), M::I(static_cast<int32_t>(id.size())), M::I(g),
                    M::I(static_cast<int32_t>(graph.size())), M::I(st), M::I(static_cast<int32_t>(station.size())),
                    M::I(0), M::I(0), M::I(0), M::I(0), M::I(0)});
    };
    const int32_t ran = page_run();
    if (ran != PB_OK) throw std::runtime_error("pb_page_run: " + std::to_string(ran) + ": " + m.error());
    EXPECT(page_host.keys_answer == PB_OK);
    EXPECT(page_host.polls > 10);
    EXPECT(page_host.levels.size() == levels.size());
    for (size_t i = 0; i < levels.size() && i < page_host.levels.size(); ++i)
      if (!same_bits(page_host.levels[i], levels[i]) || !same_bits(page_host.times[i], times[i])) {
        std::fprintf(stderr, "record %zu: the page run's level %.17g at %.17g, the flow's %.17g at %.17g\n", i,
                     page_host.levels[i], page_host.times[i], levels[i], times[i]);
        ++failures;
        break;
      }
    EXPECT(!page_host.messages.empty() && page_host.messages.back().find("\"run.finished\"") != std::string::npos);
    EXPECT(!page_host.messages.empty() && page_host.messages.back().find("\"done\"") != std::string::npos);

    // ABI 3's optional synchronous page data export copies the actual module memory before this host frees it.
    const std::string probe_graph =
        R"({"nodes":[{"id":"src","type":"probe"},{"id":"scope","type":"scope"}],"edges":[{"from":["src","y"],"to":["scope","a"]}]})";
    const std::string empty_station = R"({"objects":[]})", probe_id = "series-page";
    const int32_t probe_page = m.i32("pb_page_new", {M::I(0), M::I(0), M::I(0), M::I(0)});
    if (probe_page <= 0) throw std::runtime_error("pb_page_new: " + m.error());
    const int32_t probe_node = m.put("src");
    const int32_t probe_times = m.put(std::vector<double>{0.0, 0.0, 1.0});
    const int32_t probe_values = m.put(std::vector<double>{1.0, 11.0, 2.0, 22.0, 3.0, 33.0});
    const int32_t staged = m.i32("pb_page_data", {M::I(probe_page), M::I(probe_node), M::I(3), M::I(probe_times),
                                                  M::I(probe_values), M::I(3), M::I(2), M::I(PB_TABLE_HOLD)});
    if (staged != PB_OK) throw std::runtime_error("pb_page_data: " + m.error());
    std::memset(m.data() + probe_times, 0, 3 * sizeof(double));
    std::memset(m.data() + probe_values, 0, 6 * sizeof(double));
    m.free(probe_times);
    m.free(probe_values);
    page_host = PageHost{};
    const int32_t probe_graph_at = m.put(probe_graph), empty_station_at = m.put(empty_station),
                  probe_id_at = m.put(probe_id);
    const auto run_probe_page = [&] {
      const int32_t status =
          m.i32("pb_page_run",
                {M::I(probe_page), M::I(probe_id_at), M::I(static_cast<int32_t>(probe_id.size())), M::I(probe_graph_at),
                 M::I(static_cast<int32_t>(probe_graph.size())), M::I(empty_station_at),
                 M::I(static_cast<int32_t>(empty_station.size())), M::I(0), M::I(0), M::I(0), M::I(0), M::I(0)});
      if (status != PB_OK) std::fprintf(stderr, "page probe run: %s\n", m.error().c_str());
      return status;
    };
    EXPECT(run_probe_page() == PB_OK);
    EXPECT(!page_host.levels.empty() &&
           same_bits(page_host.levels.front(), 2.0));  // duplicate time chooses the right side
    page_host = PageHost{};
    EXPECT(run_probe_page() == PB_OK);
    EXPECT(!page_host.levels.empty() && same_bits(page_host.levels.front(), 0.0));  // one use only
    const int32_t linear_times = m.put(std::vector<double>{-1.0, 1.0});
    const int32_t linear_values = m.put(std::vector<double>{0.0, 10.0, 2.0, 20.0});
    EXPECT(m.i32("pb_page_data", {M::I(probe_page), M::I(probe_node), M::I(3), M::I(linear_times), M::I(linear_values),
                                  M::I(2), M::I(2), M::I(PB_TABLE_LINEAR)}) == PB_OK);
    m.free(linear_times);
    m.free(linear_values);
    page_host = PageHost{};
    EXPECT(run_probe_page() == PB_OK);
    EXPECT(!page_host.levels.empty() && same_bits(page_host.levels.front(), 1.0));  // linear interpolation at t = 0
    const int32_t batch_times = m.put(std::vector<double>{0.0, 1.0});
    const int32_t batch_values = m.put(std::vector<double>{4.0, 40.0, 5.0, 50.0});
    EXPECT(m.i32("pb_page_data", {M::I(probe_page), M::I(probe_node), M::I(3), M::I(batch_times), M::I(batch_values),
                                  M::I(2), M::I(2), M::I(PB_TABLE_HOLD)}) == PB_OK);
    EXPECT(m.i32("pb_page_data",
                 {M::I(probe_page), M::I(probe_node), M::I(3), M::I(static_cast<int32_t>(m.size() - sizeof(double))),
                  M::I(batch_values), M::I(2), M::I(2), M::I(PB_TABLE_HOLD)}) == PB_E_ARGUMENT);
    m.free(batch_times);
    m.free(batch_values);
    page_host = PageHost{};
    EXPECT(run_probe_page() == PB_OK);
    EXPECT(!page_host.levels.empty() &&
           same_bits(page_host.levels.front(), 0.0));  // invalid second call clears the batch
    const int32_t discard_times = m.put(std::vector<double>{0.0});
    const int32_t discard_values = m.put(std::vector<double>{8.0, 80.0});
    EXPECT(m.i32("pb_page_data", {M::I(probe_page), M::I(probe_node), M::I(3), M::I(discard_times),
                                  M::I(discard_values), M::I(1), M::I(2), M::I(PB_TABLE_HOLD)}) == PB_OK);
    EXPECT(m.i32("pb_page_data_discard", {M::I(probe_page)}) == PB_OK);
    m.free(discard_times);
    m.free(discard_values);
    page_host = PageHost{};
    EXPECT(run_probe_page() == PB_OK);
    EXPECT(!page_host.levels.empty() && same_bits(page_host.levels.front(), 0.0));  // explicit abandon
    m.free(probe_node);
    EXPECT(m.i32("pb_page_free", {M::I(probe_page)}) == PB_OK);

    // the host stops it at its 20th poll: PB_CANCELLED, and the run says so
    page_host = PageHost{.stop_after = 20};
    EXPECT(page_run() == PB_CANCELLED);
    EXPECT(page_host.polls == 20);
    EXPECT(page_host.levels.size() < levels.size());
    EXPECT(!page_host.messages.empty() && page_host.messages.back().find("\"cancelled\"") != std::string::npos);
    EXPECT(m.i32("pb_page_free", {M::I(page)}) == PB_OK);
  } catch (const std::exception& e) {
    std::fprintf(stderr, "module_host: %s\n", e.what());
    return 1;
  }
  if (failures) {
    std::fprintf(stderr, "module_host: %d check(s) failed\n", failures);
    return 1;
  }
  std::printf("module_host: the station ABI works as a host sees it, the Station page's calls too\n");
  return 0;
}
