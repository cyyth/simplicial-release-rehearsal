// A toolkit's WebAssembly plugin loaded and run by the engine (simplicial#412): the test toolkit (plugins/abi.cpp) as
// abitest.plugin.wasm (built by the WebAssembly build, PAPERBOAT_TEST_WASM_PLUGINS), against the same toolkit
// registered natively (compiled into this test under another name). A flow run with either gives the same records,
// bit for bit, and the same logs. Skipped in a build without Wasmtime or without the module.
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <iterator>
#include <optional>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <utility>
#include <vector>

#include "paperboat/core/run.hpp"
#include "paperboat/core/sample.hpp"
#include "paperboat/toolkit/descriptor.hpp"
#include "paperboat/toolkit/installer.hpp"
#include "paperboat/toolkit/module_cache.hpp"
#include "paperboat/toolkit/plugin.hpp"
#include "paperboat/toolkit/plugin_wire.hpp"
#include "paperboat/toolkit/wasm_plugin.hpp"
#include "stand_in_paperboat.hpp"

#if defined(PAPERBOAT_HAS_WASMTIME)
#include <csignal>

#include <wasmtime.h>
#endif

namespace core = paperboat::core;
namespace tk = paperboat::toolkit;
namespace fs = std::filesystem;
using core::json;

// The test toolkit's register function, compiled in natively (plugins/abi.cpp, renamed for this test).
extern "C" void abitest_native_register(tk::Registry& registry);

namespace {

const fs::path kPlugins = PAPERBOAT_TEST_WASM_PLUGINS;

// Never the user's own Paperboat home: a module's load writes its code to the precompile cache there. Every case runs
// with one of this test's own, unless a case sets another.
[[maybe_unused]] const bool kOwnHome = [] {
  const fs::path home = fs::temp_directory_path() / "pb-wasm-plugin-tests-home";
  fs::create_directories(home);
  setenv("PAPERBOAT_HOME", home.c_str(), 1);
  return true;
}();

bool ready() {
  if (!tk::wasm_plugins_available()) {
    SKIP("this build has no Wasmtime (PAPERBOAT_WASMTIME)");
  }
  if (kPlugins.empty() || !fs::is_regular_file(kPlugins / "abitest.plugin.wasm")) {
    SKIP("no abitest.plugin.wasm (PAPERBOAT_TEST_WASM_PLUGINS)");
  }
  return true;
}

const tk::Registry& native_registry() {
  static const tk::Registry r = [] {
    tk::Registry made = tk::builtins();
    abitest_native_register(made);
    return made;
  }();
  return r;
}

const tk::Registry& wasm_registry() {
  static const tk::Registry r = [] {
    tk::Registry made = tk::builtins();
    const auto loads = tk::load_plugins(made, {kPlugins});
    REQUIRE(loads.size() == 1);
    CHECK(loads[0].name == "abitest");
    CHECK(loads[0].wasm);
    CHECK(loads[0].message == "");
    REQUIRE(loads[0].ok);
    return made;
  }();
  return r;
}

const char* kDescriptor =
    "domain = \"abi\"\nimport = [\"base\", \"math\", \"signal\", \"board\", \"step\", \"abitest\"]\n";

struct Run {
  std::vector<std::string> records;  // node, t and value bits
  std::vector<std::string> logs;
  std::string status;
};

std::string bits(double v) {
  unsigned long long b;
  std::memcpy(&b, &v, sizeof b);
  return std::to_string(b);
}

Run run(const tk::Registry& registry, const json& graph, double duration, double dt = 0.01) {
  const tk::Catalog catalog = tk::load_descriptor(kDescriptor, registry);
  const core::Station station{
      .engine = "abi", .catalog = &catalog, .run = {.dt = dt, .duration = duration, .real_time = false}};
  Run out;
  out.status = core::run(
      "r", graph, nullptr, station,
      [&](const json& m) {
        if (m.value("type", "") == "log")
          out.logs.push_back(m.value("node", "") + " " + m.value("level", "") + " " + m.value("text", ""));
      },
      nullptr, {}, nullptr, nullptr, nullptr, nullptr, nullptr,
      [&](std::span<const core::Sample> samples) {
        for (const auto& s : samples) {
          std::string v;
          if (const double* d = std::get_if<double>(&s.v)) v = bits(*d);
          out.records.push_back(std::string(s.node) + " " + bits(s.t) + " " + v);
        }
      });
  return out;
}

json node(const std::string& id, const std::string& type, json params = json::object()) {
  return {{"id", id}, {"type", type}, {"params", std::move(params)}};
}
json edge(const std::string& from, const std::string& out, const std::string& to, const std::string& in) {
  return {{"from", {from, out}}, {"to", {to, in}}};
}

// A sine through the numeric amplify block, and into the tank (a state the run's solver integrates, logs on each step).
json signal_flow() {
  return {
      {"nodes",
       {node("s", "sine"), node("k", "amplify", {{"k", 3}}), node("i", "tank", {{"a", 2}}), node("g1", "graph"),
        node("g2", "graph")}},
      {"edges",
       {edge("s", "y", "k", "u"), edge("k", "y", "g1", "in"), edge("s", "y", "i", "u"), edge("i", "y", "g2", "in")}}};
}

}  // namespace

TEST_CASE("a WebAssembly plugin's templates are the toolkit's own", "[wasm-plugin]") {
  if (!ready()) return;
  const auto ours = native_registry().package("abitest");
  REQUIRE(ours.size() == wasm_registry().package("abitest").size());
  for (const tk::Template* t : ours) {
    INFO(t->name);
    const tk::Template* w = wasm_registry().find(t->name);
    REQUIRE(w);
    CHECK(tk::plugin_wire::def_json(t->def) == tk::plugin_wire::def_json(w->def));
    CHECK(static_cast<bool>(t->make) == static_cast<bool>(w->make));
    CHECK(static_cast<bool>(t->make_step) == static_cast<bool>(w->make_step));
    CHECK(static_cast<bool>(t->check) == static_cast<bool>(w->check));
  }
  // its check runs in the module, with the toolkit's message
  const tk::Template& tank = *wasm_registry().find("abitest/tank");
  CHECK_NOTHROW(tank.check(tank.def, {}));
  tk::BlockDef bare = tank.def;
  bare.params.clear();
  CHECK_THROWS_WITH(tank.check(bare, {}), "tank needs a param");
}

TEST_CASE("a flow with a WebAssembly plugin's blocks gives the native plugin's records, bit for bit", "[wasm-plugin]") {
  if (!ready()) return;
  const Run native = run(native_registry(), signal_flow(), 1.0);
  const Run wasm = run(wasm_registry(), signal_flow(), 1.0);
  INFO((native.logs.empty() ? std::string() : native.logs.back()));
  REQUIRE(native.status == "done");
  CHECK(wasm.status == "done");
  CHECK(native.records.size() > 100);
  CHECK(wasm.records == native.records);
  CHECK(wasm.logs == native.logs);
}

TEST_CASE("a WebAssembly plugin's step runs in a Step flow as the native one", "[wasm-plugin]") {
  if (!ready()) return;
  const json flow = {{"flow", "step"},
                     {"nodes",
                      {node("start", "start"), node("c", "constant", {{"value", 7}}), node("t", "take"),
                       node("g", "graph"), node("stop", "stop")}},
                     {"edges",
                      {edge("start", "next", "t", "in"), edge("c", "y", "t", "x"), edge("t", "out", "stop", "in"),
                       edge("t", "took", "g", "in")}}};
  const Run native = run(native_registry(), flow, 1.0, 0.1);
  const Run wasm = run(wasm_registry(), flow, 1.0, 0.1);
  CHECK(wasm.status == native.status);
  CHECK(wasm.records == native.records);
}

TEST_CASE("a WebAssembly plugin's failures are the toolkit's, and what can't load is reported", "[wasm-plugin]") {
  if (!ready()) return;
  // a block that throws: the run fails with its message, as natively
  const json flow = {{"nodes", {node("c", "constant"), node("i", "tank"), node("g", "graph")}},
                     {"edges", {edge("c", "y", "i", "u"), edge("i", "y", "g", "in")}}};
  const tk::Catalog catalog = tk::load_descriptor(kDescriptor, wasm_registry());
  auto made = catalog.find("tank")->make({{"a", 1.0}}, {});
  CHECK_THROWS_WITH(made->step(tk::Context{}, {{"say", std::string("throw")}}), "told to throw at t = 0.000000");
  // a handle can't leave the module
  auto image = catalog.find("image")->make({}, {});
  CHECK_THROWS_AS(image->step(tk::Context{}, {}), tk::plugin_wire::Unsupported);
  // not a module, and a module that isn't a plugin: reported, never fatal
  const fs::path dir = fs::temp_directory_path() / "pb-wasm-plugin-test";
  fs::create_directories(dir);
  std::ofstream(dir / "junk.plugin.wasm") << "not wasm";
  tk::Registry r = tk::builtins();
  const auto loads = tk::load_plugins(r, {dir});
  REQUIRE(loads.size() == 1);
  CHECK_FALSE(loads[0].ok);
  CHECK(loads[0].message.starts_with("not a WebAssembly module"));
  fs::remove_all(dir);
}

namespace {

// Environment variables set for a test and put back after it.
struct Env {
  std::vector<std::pair<std::string, std::optional<std::string>>> saved;
  void set(const char* name, const std::optional<std::string>& value) {
    const char* v = std::getenv(name);
    saved.emplace_back(name, v ? std::optional<std::string>(v) : std::nullopt);
    value ? setenv(name, value->c_str(), 1) : unsetenv(name);
  }
  ~Env() {
    for (auto it = saved.rbegin(); it != saved.rend(); ++it)
      it->second ? setenv(it->first.c_str(), it->second->c_str(), 1) : unsetenv(it->first.c_str());
  }
};

void write_file(const fs::path& path, const std::string& text) {
  fs::create_directories(path.parent_path());
  std::ofstream(path) << text;
}

const tk::ToolkitEntry* listed(const std::vector<tk::ToolkitEntry>& list, std::string_view name) {
  const auto it = std::ranges::find_if(list, [&](const auto& t) { return t.name == name; });
  return it == list.end() ? nullptr : &*it;
}

}  // namespace

#if defined(PAPERBOAT_HAS_WASMTIME)
namespace {

// Wasmtime turns a trap into an error through its signal handlers (SIGILL, SIGSEGV, …), installed when the first
// engine is made. Catch2 puts its own fatal-signal handlers over them for each test case, which would end the test at
// the first trap: so Wasmtime's are taken here, before Catch2 runs, and put back while a hostile module runs. The
// engine itself installs none over them (only SIGINT and SIGTERM).
constexpr int kTrapSignals[] = {SIGILL, SIGSEGV, SIGBUS, SIGFPE};
struct sigaction g_wasmtime_handlers[std::size(kTrapSignals)];
[[maybe_unused]] const bool kWasmtimeHandlers = [] {
  wasm_engine_delete(wasm_engine_new());  // Wasmtime's handlers, installed once per process
  for (std::size_t i = 0; i < std::size(kTrapSignals); ++i)
    sigaction(kTrapSignals[i], nullptr, &g_wasmtime_handlers[i]);
  return true;
}();
struct WasmtimeSignals {
  struct sigaction catch2[std::size(kTrapSignals)];
  WasmtimeSignals() {
    for (std::size_t i = 0; i < std::size(kTrapSignals); ++i)
      sigaction(kTrapSignals[i], &g_wasmtime_handlers[i], &catch2[i]);
  }
  ~WasmtimeSignals() {
    for (std::size_t i = 0; i < std::size(kTrapSignals); ++i) sigaction(kTrapSignals[i], &catch2[i], nullptr);
  }
  WasmtimeSignals(const WasmtimeSignals&) = delete;
  WasmtimeSignals& operator=(const WasmtimeSignals&) = delete;
};

// A module that answers the plugin ABI as a broken or hostile one would: its catalog is one block, "hostile/b", and
// `alloc` and `call` (an instance's every op) are what each case makes them. Built from WAT by Wasmtime's own wat2wasm.
fs::path hostile(const std::string& name, const std::string& alloc, const std::string& call,
                 const std::string& extra = "") {
  tk::Template t;
  t.name = "hostile/b";
  t.def.type = "b";
  t.make = [](const tk::Values&, const tk::Config&) -> std::unique_ptr<tk::Block> { return nullptr; };
  const std::string catalog = json{{"abi", 1}, {"templates", {tk::plugin_wire::template_json(t)}}}.dump();
  std::string data;
  char hex[4];
  for (const char c : catalog) std::snprintf(hex, sizeof hex, "\\%02x", static_cast<unsigned char>(c)), data += hex;
  const std::string n = std::to_string(catalog.size());
  // every call keeps the result's place at 800 ({pointer, size}): read there when `extra` exports
  // pb_plugin_result_slot; a call that sets $strict makes pb_plugin_result and pb_plugin_result_size trap after it
  const std::string wat = R"((module
  (import "paperboat_plugin" "log" (func $log (param i32 i32 i32 i32)))
  (import "paperboat_plugin" "set_variable" (func $set_variable (param i32 i32 i32 i32) (result i32)))
  (memory (export "memory") 1)
  (data (i32.const 1024) ")" +
                          data + R"(")
  (global $rp (mut i32) (i32.const 1024))
  (global $rs (mut i32) (i32.const )" +
                          n + R"())
  (global $strict (mut i32) (i32.const 0))
  (func $sync (param i32) (result i32) (i32.store (i32.const 800) (global.get $rp)) (i32.store (i32.const 804) (global.get $rs)) local.get 0)
  (func (export "pb_plugin_abi") (result i32) i32.const 1)
  (func (export "pb_plugin_alloc") (param i32) (result i32) )" +
                          alloc + R"()
  (func (export "pb_plugin_free") (param i32))
  (func (export "pb_plugin_error") (result i32) i32.const 0)
  (func (export "pb_plugin_result") (result i32) (if (global.get $strict) (then unreachable)) global.get $rp)
  (func (export "pb_plugin_result_size") (result i32) (if (global.get $strict) (then unreachable)) global.get $rs)
  (func (export "pb_plugin_catalog") (result i32) (global.set $rp (i32.const 1024)) (global.set $rs (i32.const )" +
                          n + R"()) (call $sync (i32.const 0)))
  (func (export "pb_plugin_check") (param i32 i32) (result i32) i32.const 0)
  (func (export "pb_plugin_make") (param i32 i32) (result i32)
    (i32.store8 (i32.const 512) (i32.const 0)) (global.set $rp (i32.const 512)) (global.set $rs (i32.const 1)) (call $sync (i32.const 1)))
  (func (export "pb_plugin_call") (param i32 i32 i32 i32) (result i32) )" +
                          call + R"( call $sync)
  (func (export "pb_plugin_drop") (param i32) (result i32) i32.const 0)
  )" + extra + ")";
  wasm_byte_vec_t bytes;
  if (wasmtime_error_t* e = wasmtime_wat2wasm(wat.data(), wat.size(), &bytes)) {
    wasm_byte_vec_t m;
    wasmtime_error_message(e, &m);
    const std::string why(m.data, m.size);
    wasm_byte_vec_delete(&m);
    wasmtime_error_delete(e);
    FAIL("the test's WAT: " << why);
  }
  const fs::path dir = fs::temp_directory_path() / "pb-wasm-plugin-hostile" / name;
  fs::create_directories(dir);
  const fs::path file = dir / "hostile.plugin.wasm";
  std::ofstream(file, std::ios::binary).write(bytes.data, static_cast<std::streamsize>(bytes.size));
  wasm_byte_vec_delete(&bytes);
  return file;
}

// The block "hostile/b" of a hostile module, made.
std::unique_ptr<tk::Block> make_hostile(tk::Registry& r, const fs::path& wasm) {
  REQUIRE(tk::load_wasm_plugin(r, wasm) == std::vector<std::string>{"hostile/b"});
  return r.find("hostile/b")->make({}, {});
}

}  // namespace

// The scratchpad (simplicial#412): its WebAssembly plugins read the folder the page has open, read-only, and nothing
// else, in a store of their own per folder; a file param outside it is refused, naming it.
TEST_CASE("in the scratchpad, a WebAssembly plugin reads the folder the page has open, and nothing else",
          "[wasm-plugin]") {
  if (!ready()) return;
  const fs::path base = fs::temp_directory_path() / "pb-wasm-opened-folder";
  fs::remove_all(base);
  const fs::path a = base / "a", b = base / "b", outside = base / "outside";
  for (const auto& d : {a, b, outside}) fs::create_directories(d);
  std::ofstream(a / "data.txt") << "12345";
  std::ofstream(b / "data.txt") << "123";
  std::ofstream(outside / "secret.txt") << "1234567";
  fs::create_symlink(outside / "secret.txt", a / "link.txt");  // inside by its name, outside where it leads
  const tk::Template* peek = wasm_registry().find("abitest/peek");
  REQUIRE(peek);
  const auto make = [&](const std::string& path) { return peek->make({}, {{"path", path}}); };
  const auto size = [&](const std::string& path) { return tk::get_or(make(path)->outputs(), "size", -1.0); };
  using Catch::Matchers::ContainsSubstring;

  // outside the scratchpad (a station's process, the CLI): the store it was loaded with, here no folder at all
  CHECK_THROWS_WITH(size((a / "data.txt").string()), ContainsSubstring("can't read"));
  std::unique_ptr<tk::Block> from_a;
  {
    const tk::OpenedFolder opened(a);
    CHECK(size("data.txt") == 5);  // relative to the folder
    CHECK(size((a / "data.txt").string()) == 5);
    CHECK_THROWS_WITH(size((outside / "secret.txt").string()),
                      ContainsSubstring("outside the folder you opened, " + a.string()));
    CHECK_THROWS_WITH(size("../outside/secret.txt"), ContainsSubstring("outside the folder you opened"));
    CHECK_THROWS_WITH(size("link.txt"), ContainsSubstring("can't read"));  // WASI keeps it in the folder
    from_a = make("data.txt");
  }
  {
    const tk::OpenedFolder none{fs::path()};  // the Start page: nothing open
    CHECK_THROWS_WITH(size("data.txt"), ContainsSubstring("no folder is open"));
  }
  {
    const tk::OpenedFolder opened(b);  // another folder: a store of its own
    CHECK(size("data.txt") == 3);
    CHECK_THROWS_WITH(size((a / "data.txt").string()),
                      ContainsSubstring("outside the folder you opened, " + b.string()));
  }
  CHECK(tk::get_or(from_a->outputs(), "size", -1.0) == 5);  // a block keeps the store it was made in
  from_a.reset();
  fs::remove_all(base);
}

TEST_CASE("a WebAssembly plugin's pointers, lengths and traps are errors, never the host's crash", "[wasm-plugin]") {
  using Catch::Matchers::ContainsSubstring;
  const WasmtimeSignals signals;
  const std::string fine = "i32.const 4096";
  SECTION("an input buffer outside its memory") {
    tk::Registry r;
    CHECK_THROWS_WITH(make_hostile(r, hostile("alloc", "i32.const 0xffff0000", "unreachable")),
                      ContainsSubstring("outside its memory"));
  }
  SECTION("an input buffer that ends outside its memory") {
    tk::Registry r;
    CHECK_THROWS_WITH(make_hostile(r, hostile("alloc-end", "i32.const 65530", "unreachable")),
                      ContainsSubstring("outside its memory"));
  }
  SECTION("a trap") {
    tk::Registry r;
    auto b = make_hostile(r, hostile("trap", fine, "unreachable"));
    CHECK_THROWS_WITH(b->step(tk::Context{}, {}), ContainsSubstring("stopped"));
    CHECK_THROWS_WITH(b->step(tk::Context{}, {}), ContainsSubstring("stopped"));  // and again: the host goes on
  }
  SECTION("an answer outside its memory") {
    tk::Registry r;
    auto b = make_hostile(
        r, hostile("answer", fine, "(global.set $rp (i32.const 65000)) (global.set $rs (i32.const 1000)) i32.const 0"));
    CHECK_THROWS_WITH(b->step(tk::Context{}, {}), ContainsSubstring("outside its memory"));
  }
  SECTION("a module from before pb_plugin_result_slot: its results read by asking") {
    tk::Registry r;
    auto b = make_hostile(
        r,
        hostile(
            "no-slot", fine,
            "(i32.store (i32.const 768) (i32.const 0)) (global.set $rp (i32.const 768)) (global.set $rs (i32.const 4)) i32.const 0"));
    CHECK(b->step(tk::Context{}, {}).empty());  // no values
  }
  const std::string slot = R"((func (export "pb_plugin_result_slot") (result i32) i32.const 800))";
  const std::string empty =
      "(i32.store (i32.const 768) (i32.const 0)) (global.set $rp (i32.const 768)) (global.set $rs (i32.const 4))";
  SECTION("a result slot read in place of the two calls") {
    tk::Registry r;
    auto b = make_hostile(r, hostile("slot", fine, empty + " (global.set $strict (i32.const 1)) i32.const 0", slot));
    CHECK(b->step(tk::Context{}, {}).empty());  // read at the slot: pb_plugin_result would have trapped
  }
  SECTION("a result slot outside its memory") {
    tk::Registry r;
    CHECK_THROWS_WITH(
        tk::load_wasm_plugin(r, hostile("slot-out", fine, "i32.const 0",
                                        R"((func (export "pb_plugin_result_slot") (result i32) i32.const 65532))")),
        ContainsSubstring("outside its memory"));
  }
  SECTION("a result slot that points outside its memory") {
    tk::Registry r;
    auto b = make_hostile(
        r, hostile("slot-points-out", fine,
                   "(global.set $rp (i32.const 65000)) (global.set $rs (i32.const 1000)) i32.const 0", slot));
    CHECK_THROWS_WITH(b->step(tk::Context{}, {}), ContainsSubstring("outside its memory"));
  }
  SECTION("a log whose text is outside its memory: a trap in the module, not an exception through Wasmtime") {
    tk::Registry r;
    auto b = make_hostile(
        r, hostile("log", fine,
                   "(call $log (i32.const 0xffffff00) (i32.const 64) (i32.const 0) (i32.const 0)) i32.const 0"));
    CHECK_THROWS_WITH(b->step(tk::Context{}, {}), ContainsSubstring("outside its memory"));
  }
  SECTION("a variable whose value doesn't read") {
    tk::Registry r;
    auto b = make_hostile(
        r, hostile("variable", fine,
                   "(drop (call $set_variable (i32.const 0) (i32.const 0) (i32.const 0) (i32.const 5))) i32.const 0"));
    CHECK_THROWS_WITH(b->step(tk::Context{}, {}), ContainsSubstring("ends too soon"));
  }
  fs::remove_all(fs::temp_directory_path() / "pb-wasm-plugin-hostile");
}
#endif

TEST_CASE("a toolkit installs with its WebAssembly plugin, with no compiler, and lists as wasm", "[wasm-plugin]") {
  if (!ready()) return;
  // An installed Simplicial (an SDK, no engine sources) on a computer with neither CMake nor a C++ compiler: with
  // the plugin given (paperboat fetched it and checked its sha256), nothing is built, so neither is asked for.
  const fs::path tmp = fs::temp_directory_path() / "pb-wasm-plugin-install";
  std::error_code ec;
  fs::remove_all(tmp, ec);
  const fs::path release = tmp / "simplicial";
  write_file(release / "lib" / "cmake" / "Paperboat" / "PaperboatConfig.cmake", "# an installed SDK\n");
  const fs::path source = tmp / "source-abitest";
  write_file(source / "toolkit.toml", "name = \"abitest\"\noptional = true\nregister = [\"register_abitest\"]\n");
  write_file(source / "CMakeLists.txt", "add_library(paperboat_fixture_abitest INTERFACE)\n");
  fs::create_directories(tmp / "bin");
  Env env;
  env.set("PAPERBOAT_BIN",
          stand_in::paperboat(tmp / "listing", "[[toolkits]]\nname = \"abitest\"\nkind = \"optional\"\nrepo = \"" +
                                                   source.generic_string() + "\"\n")
              .string());
  env.set("PAPERBOAT_HOME", (tmp / "home").string());
  env.set("PATH", (tmp / "bin").string());
  env.set("CXX", std::nullopt);
  env.set("PAPERBOAT_ADDON_PLUGIN", std::nullopt);
  const fs::path toolkit = tmp / "home" / "toolkits" / "abitest";
  REQUIRE(tk::toolkits_dir(release) == tmp / "home" / "toolkits");

  // a file that isn't a plugin: refused before anything is written
  write_file(tmp / "junk.plugin.wasm", "not wasm");
  const auto junk =
      tk::install_toolkit("abitest", "local", release, tk::HostBuild{}, {}, source.string(), tmp / "junk.plugin.wasm");
  CAPTURE(junk.message);
  CHECK_FALSE(junk.ok);
  CHECK_THAT(junk.message, Catch::Matchers::ContainsSubstring("not a WebAssembly module"));
  CHECK_FALSE(fs::exists(toolkit));
  CHECK_FALSE(
      tk::install_toolkit("abitest", "local", release, tk::HostBuild{}, {}, source.string(), tmp / "none.plugin.wasm")
          .ok);
  CHECK_FALSE(fs::exists(toolkit));
#if defined(PAPERBOAT_HAS_WASMTIME)
  // another toolkit's plugin (its blocks are hostile/…, not abitest/…): refused too, naming what it has
  const auto other = tk::install_toolkit("abitest", "local", release, tk::HostBuild{}, {}, source.string(),
                                         hostile("other", "i32.const 4096", "unreachable"));
  CAPTURE(other.message);
  CHECK_FALSE(other.ok);
  CHECK_THAT(other.message, Catch::Matchers::ContainsSubstring("hostile/b"));
  CHECK_FALSE(fs::exists(toolkit));
#endif

  // the plugin: installed as lib/<name>.plugin.wasm, whatever its file was called, and nothing built
  const auto ok = tk::install_toolkit("abitest", "local", release, tk::HostBuild{}, {}, source.string(),
                                      kPlugins / "abitest.plugin.wasm");
  CAPTURE(ok.message);
  REQUIRE(ok.ok);
  CHECK(fs::is_regular_file(toolkit / "lib" / "abitest.plugin.wasm"));
  CHECK_FALSE(fs::exists(toolkit / ".installing"));
  const auto list = tk::list_toolkits(release, {});
  const tk::ToolkitEntry* entry = listed(list, "abitest");
  REQUIRE(entry);
  CHECK(entry->installed);
  CHECK(entry->plugin == "wasm");
  CHECK(json::parse(tk::toolkits_json(list)).at(1).value("plugin", "") == "wasm");
  // and the engine loads it from there
  tk::Registry r = tk::builtins();
  const auto loads = tk::load_plugins(r, {tmp / "home" / "toolkits"});
  REQUIRE(loads.size() == 1);
  CHECK(loads[0].name == "abitest");
  CHECK(loads[0].wasm);
  CHECK(loads[0].ok);
  CHECK(r.all().size() > tk::builtins().all().size());

  // as `paperboat package install` passes it (addons.toml has no word for it, so an older paperboat still works)
  fs::remove_all(toolkit, ec);
  env.set("PAPERBOAT_ADDON_PLUGIN", (kPlugins / "abitest.plugin.wasm").string());
  const auto from_env = tk::install_toolkit("abitest", "local", release, tk::HostBuild{}, {}, source.string());
  CAPTURE(from_env.message);
  CHECK(from_env.ok);
  CHECK(fs::is_regular_file(toolkit / "lib" / "abitest.plugin.wasm"));

  // without one, a reinstall builds the native plugin, which needs the compiler, and no old module stays behind
  env.set("PAPERBOAT_ADDON_PLUGIN", std::nullopt);
  const auto native =
      tk::install_toolkit("abitest", "local", release,
                          tk::HostBuild{.source_dir = {}, .build_dir = {}, .skip_rebuild = true}, {}, source.string());
  CAPTURE(native.message);
  CHECK(native.ok);
  CHECK_FALSE(fs::exists(toolkit / "lib" / "abitest.plugin.wasm"));
  CHECK(listed(tk::list_toolkits(release, {}), "abitest")->plugin != "wasm");
  fs::remove_all(tmp, ec);
}

namespace {

std::string slurp(const fs::path& f) {
  std::ifstream in(f, std::ios::binary);
  return {std::istreambuf_iterator<char>(in), {}};
}

// The test toolkit's module loaded once more, into a registry of its own.
bool loads_abitest() {
  tk::Registry r;
  return !tk::load_wasm_plugin(r, kPlugins / "abitest.plugin.wasm").empty();
}

// PAPERBOAT_HOME for a test, put back after it.
struct Home {
  std::optional<std::string> was;
  explicit Home(const fs::path& dir) {
    if (const char* v = std::getenv("PAPERBOAT_HOME")) was = v;
    setenv("PAPERBOAT_HOME", dir.c_str(), 1);
  }
  ~Home() { was ? setenv("PAPERBOAT_HOME", was->c_str(), 1) : unsetenv("PAPERBOAT_HOME"); }
};

}  // namespace

TEST_CASE("the precompile cache's key and header are paperboat's (docs/runtime.md)", "[wasm-plugin][cache]") {
  namespace mc = tk::module_cache;
  // the documented example: words sorted, once each, one space; the first 16 hex of their SHA-256
  CHECK(mc::cpu_key("x86_64", "fpu sse2 avx2") == "x86_64-bf17f8520e471888");
  CHECK(mc::cpu_key("x86_64", "sse2  avx2 fpu sse2") == "x86_64-bf17f8520e471888");
  CHECK(mc::cpu_features("processor\t: 0\nflags\t\t: fpu sse2\n\nprocessor\t: 1\nflags\t\t: other\n") == "fpu sse2");
  CHECK(mc::cpu_features("processor\t: 0\nFeatures\t: fp asimd\n") == "fp asimd");
  CHECK(tk::sha256_hex("abc") == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
  CHECK(tk::sha256_hex(std::string(1000, 'a')) == "41edece42d63e8d9bf515a9ba6932e1c20cbc9f5a5d134645adb5db1b9737ea3");
  const mc::Key k{"48.0.11", "x86_64-bf17f8520e471888", tk::sha256_hex("module")};
  CHECK(mc::file("/c", k) == fs::path("/c/48.0.11/x86_64-bf17f8520e471888") / (k.sha256 + ".cwasm"));
  CHECK(mc::header(k, "abc") == "paperboat-cwasm 1\nwasmtime 48.0.11\ncpu x86_64-bf17f8520e471888\nmodule " + k.sha256 +
                                    "\npayload " + tk::sha256_hex("abc") + "\nbytes 3\n\n");
  CHECK(mc::payload(mc::header(k, "abc") + "abc", k) == std::optional<std::string_view>("abc"));
  CHECK_FALSE(mc::payload(mc::header(k, "abc") + "ab", k));   // torn
  CHECK_FALSE(mc::payload(mc::header(k, "abc") + "abd", k));  // flipped
  CHECK_FALSE(mc::payload(mc::header(k, "abc") + "abc",
                          mc::Key{"48.0.11", k.cpu, tk::sha256_hex("other")}));  // another module's
  CHECK_THROWS(mc::file("/c", mc::Key{"../x", k.cpu, k.sha256}));
}

TEST_CASE("a WebAssembly plugin compiles once: later loads read the precompile cache", "[wasm-plugin][cache]") {
  if (!ready()) return;
  const fs::path home = fs::temp_directory_path() / "pb-wasm-plugin-cache";
  std::error_code ec;
  fs::remove_all(home, ec);
  const Home at(home);
  const std::string module = slurp(kPlugins / "abitest.plugin.wasm");
  const tk::module_cache::Key k = tk::module_cache::key(module, tk::wasmtime_version());
  CHECK(k.wasmtime == "48.0.11");
  const fs::path cwasm = home / "cache" / "modules" / k.wasmtime / k.cpu / (k.sha256 + ".cwasm");

  // the first load compiles it and keeps the code, with paperboat's header
  CHECK(loads_abitest());
  REQUIRE(fs::is_regular_file(cwasm));
  const std::string kept = slurp(cwasm);
  CHECK(kept.starts_with("paperboat-cwasm 1\nwasmtime 48.0.11\ncpu " + k.cpu + "\nmodule " + k.sha256 + "\n"));
  CHECK((fs::status(cwasm).permissions() & (fs::perms::group_all | fs::perms::others_all)) == fs::perms::none);

  // the next load reads it, and marks it used
  fs::last_write_time(cwasm, fs::file_time_type::clock::now() - std::chrono::hours(48));
  const auto before = fs::last_write_time(cwasm);
  CHECK(loads_abitest());
  // a bool for Catch2: libc++'s file_time_type counts in __int128, which it can't print (#368)
  CHECK((fs::last_write_time(cwasm) > before));
  CHECK(slurp(cwasm) == kept);

  // one torn: refused, compiled again and replaced, and the plugin still loads
  std::ofstream(cwasm, std::ios::binary | std::ios::trunc) << kept.substr(0, kept.size() / 2);
  CHECK(loads_abitest());
  CHECK(slurp(cwasm) == kept);

  // a cache that can't be written: compiled each time, still loads
  fs::remove_all(home / "cache", ec);
  std::ofstream(home / "cache") << "a file where the folder would be";
  CHECK(loads_abitest());
  fs::remove_all(home, ec);
}

TEST_CASE("the cost of a call into a WebAssembly plugin, per tick", "[wasm-plugin][.timing]") {
  if (!ready()) return;
  // hidden ([.timing]): `paperboat_wasm_plugin_tests "[.timing]"` prints the time per step of a flow of 20 amplify blocks in a
  // chain, native and WebAssembly, for simplicial#412's report
  json nodes = json::array({node("s", "sine")}), edges = json::array();
  std::string last = "s";
  for (int i = 0; i < 20; ++i) {
    const std::string id = "k" + std::to_string(i);
    nodes.push_back(node(id, "amplify", {{"k", 1.0001}}));
    edges.push_back(edge(last, "y", id, "u"));
    last = id;
  }
  nodes.push_back(node("g", "graph"));
  edges.push_back(edge(last, "y", "g", "in"));
  const json flow = {{"nodes", nodes}, {"edges", edges}};
  const auto time = [&](const tk::Registry& r) {
    const auto start = std::chrono::steady_clock::now();
    const Run out = run(r, flow, 100.0, 0.001);  // 100 001 steps
    const double s = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    REQUIRE(out.status == "done");
    return s / 100001 * 1e6;
  };
  (void)time(native_registry());
  (void)time(wasm_registry());
  const double native = time(native_registry()), wasm = time(wasm_registry());
  std::printf("per step, 20 numeric amplify blocks: native %.2f us, WebAssembly %.2f us; per call %.3f us more\n",
              native, wasm, (wasm - native) / 20);
}
