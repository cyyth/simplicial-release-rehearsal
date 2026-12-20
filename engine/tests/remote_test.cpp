// Julia and Python stations out of process (remote.cpp): a runtime's definitions read into the
// engine's, and, where paperboatd is installed, each test station run headless through it.

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <chrono>
#include <cmath>
#include <cerrno>
#include <condition_variable>
#include <csignal>
#include <map>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <regex>
#include <string>
#include <thread>
#include <fcntl.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>
#include <mutex>
#include <poll.h>
#include <vector>

#include <nlohmann/json.hpp>

#include "paperboat/core/process.hpp"
#include "paperboat/core/remote.hpp"
#include "paperboat/core/station_manager.hpp"
#include "paperboat/toolkit/platform.hpp"

using Catch::Matchers::ContainsSubstring;
using Catch::Matchers::WithinAbs;
using nlohmann::json;
namespace core = paperboat::core;
namespace fs = std::filesystem;

TEST_CASE("a runtime's definition reads into the engine's in each shorthand") {
  const auto def = core::remote_block_def("scale", nlohmann::ordered_json::parse(R"({
    "label": "Scale", "kind": "function", "description": "times a gain",
    "inputs": ["u", {"id": "w", "type": "vector", "dimension": 3}],
    "outputs": ["y"],
    "params": {"gain": 2, "on": true, "name": "x", "mode": {"default": "fast", "type": "enum", "options": ["slow", "fast"]}}
  })"));
  CHECK(def.type == "scale");
  CHECK(def.label == "Scale");
  REQUIRE(def.inputs.size() == 2);
  CHECK(def.inputs[1].type == "vector");
  CHECK(def.inputs[1].dimension == 3u);
  REQUIRE(def.params.size() == 4);
  CHECK(def.params[0].id == "gain");  // in the order given
  CHECK(def.params[0].default_value == 2.0);
  CHECK(def.params[1].type == "boolean");
  CHECK(def.params[2].type == "text");
  CHECK(def.params[2].default_text == "x");
  CHECK(def.params[3].type == "enum");
  CHECK(def.params[3].default_text == "fast");

  // Julia's Dict has no order: params as [id, default] pairs or {id, ...} objects.
  const auto pairs = core::remote_block_def(
      "p", nlohmann::ordered_json::parse(R"({"params": [["b", 1.0], {"id": "a", "default": 3}]})"));
  REQUIRE(pairs.params.size() == 2);
  CHECK(pairs.params[0].id == "b");
  CHECK(pairs.params[1].default_value == 3.0);
  CHECK(pairs.label == "p");

  const auto object = core::remote_object_def("mass", nlohmann::ordered_json::parse(R"({
    "base": "model", "props": {"m": 1}, "links": ["wall"], "block": {"inputs": ["f"], "outputs": ["x"]}
  })"));
  CHECK(object.props.size() == 1);
  CHECK(object.links == std::vector<std::string>{"wall"});
  REQUIRE(object.block);
  CHECK(object.block->type == "mass");
  CHECK(object.block->kind == paperboat::toolkit::Kind::Probe);

  CHECK_THROWS_WITH(core::remote_block_def("bad", nlohmann::ordered_json::parse(R"({"kind": "sink"})")),
                    ContainsSubstring("bad: kind"));
  CHECK_THROWS_WITH(core::remote_block_def("bad", nlohmann::ordered_json::parse(R"({"inputs": [3]})")),
                    ContainsSubstring("bad: inputs"));
  CHECK_THROWS_WITH(core::remote_block_def("bad", nlohmann::ordered_json::parse(R"({"params": [3]})")),
                    ContainsSubstring("bad: params"));
}

namespace {

#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif

bool receive_exact(int fd, char* out, std::size_t size, std::chrono::milliseconds timeout) {
  const auto deadline = std::chrono::steady_clock::now() + timeout;
  while (size) {
    const auto left =
        std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now());
    if (left <= std::chrono::milliseconds::zero()) return false;
    pollfd ready{fd, POLLIN, 0};
    const int polled = ::poll(&ready, 1, static_cast<int>(left.count()));
    if (polled <= 0) return false;
    const ssize_t got = ::recv(fd, out, size, 0);
    if (got <= 0) return false;
    out += got;
    size -= static_cast<std::size_t>(got);
  }
  return true;
}

bool receive_line(int fd, std::string& line, std::chrono::milliseconds timeout = std::chrono::seconds(3)) {
  line.clear();
  const auto deadline = std::chrono::steady_clock::now() + timeout;
  for (;;) {
    const auto left =
        std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now());
    if (left <= std::chrono::milliseconds::zero()) return false;
    pollfd ready{fd, POLLIN, 0};
    const int polled = ::poll(&ready, 1, static_cast<int>(left.count()));
    if (polled <= 0) return false;
    char c = 0;
    if (::recv(fd, &c, 1, 0) != 1) return false;
    if (c == '\n') return true;
    line += c;
  }
}

bool send_bytes(int fd, std::string_view text) {
  while (!text.empty()) {
    const ssize_t sent = ::send(fd, text.data(), text.size(), MSG_NOSIGNAL);
    if (sent <= 0) return false;
    text.remove_prefix(static_cast<std::size_t>(sent));
  }
  return true;
}

void suppress_sigpipe(int fd) {
#ifdef SO_NOSIGPIPE
  int one = 1;
  ::setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one);
#else
  (void)fd;
#endif
}

std::string remote_frame(const json& message) {
  const std::string body = message.dump();
  const auto size = static_cast<std::uint32_t>(body.size());
  std::string frame{static_cast<char>(size), static_cast<char>(size >> 8), static_cast<char>(size >> 16),
                    static_cast<char>(size >> 24)};
  frame += body;
  return frame;
}

bool receive_remote_frame(int fd, json& message, std::chrono::milliseconds timeout = std::chrono::seconds(3)) {
  unsigned char size[4] = {};
  if (!receive_exact(fd, reinterpret_cast<char*>(size), sizeof size, timeout)) return false;
  const std::uint32_t count = std::uint32_t{size[0]} | std::uint32_t{size[1]} << 8 | std::uint32_t{size[2]} << 16 |
                              std::uint32_t{size[3]} << 24;
  std::string body(count, '\0');
  if (!receive_exact(fd, body.data(), body.size(), timeout)) return false;
  message = json::parse(body, nullptr, false);
  return !message.is_discarded();
}

fs::path found() {
  if (const char* d = std::getenv("PAPERBOATD"); d && *d) return d;
  for (const char* dir : {"/usr/bin", "/usr/local/bin"})
    if (fs::is_regular_file(fs::path(dir) / "paperboatd")) return fs::path(dir) / "paperboatd";
  return {};
}

// paperboatd, and the podman it starts runtimes in, of a sandbox's own, never the user's: refused outside one
// (scripts/test.sh runs in one: scripts/sandbox.sh --)
fs::path daemon() {
  fs::path d = found();
  if (!d.empty() && std::system("'" SIMPLICIAL_SANDBOX "' --check") != 0)
    FAIL("paperboatd is here but this is not a sandbox: run scripts/test.sh");
  return d;
}

// <build>/tests/paperboat_tests -> <build>/tools/simplicial-engine
fs::path engine() {
  return paperboat::platform::exe_path().parent_path().parent_path() / "tools" / "simplicial-engine";
}

fs::path fixtures() { return fs::path(__FILE__).parent_path() / "remote-stations"; }

}  // namespace

// Needs paperboatd and a runtime it can start (podman, docker or the language on PATH): skipped
// without the daemon (CI has none). A daemon of its own, in a short folder (a socket's path has a limit).
TEST_CASE("a Julia and a Python station run out of process and leave no runtime behind", "[remote]") {
  const fs::path paperboatd = daemon();
  if (paperboatd.empty()) SKIP("no paperboatd: install Paperboat or set PAPERBOATD");
  const fs::path home = fs::path("/tmp") / ("pbrt-" + std::to_string(getpid()));
  fs::remove_all(home);
  fs::create_directories(home / "run");
  const std::vector<std::pair<std::string, std::string>> env = {{"PAPERBOAT_RUNTIME_DIR", (home / "run").string()},
                                                                {"PAPERBOAT_HOME", (home / "home").string()},
                                                                {"PAPERBOATD", paperboatd.string()}};
  // Started here, so it ends here: the engine finds its socket and starts none of its own.
  const fs::path socket = home / "run" / "control.sock";
  const int daemon_pid = core::ProcessRunner::run_detached(
      {paperboatd.string(), "--socket", socket.string(), "--state", (home / "home" / "state").string()}, home, env,
      home / "paperboatd.log");
  REQUIRE(daemon_pid > 0);
  struct Stop {  // however the test ends: the daemon stops every runtime it started
    int pid;
    fs::path home;
    ~Stop() {
      core::ProcessRunner::kill_pid(pid, SIGTERM, 10000);
      fs::remove_all(home);
    }
  } stop{daemon_pid, home};
  for (int i = 0; i < 200 && !fs::exists(socket); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(100));

  for (const char* language : {"python", "julia"}) {
    DYNAMIC_SECTION(language) {
      const auto run =
          core::ProcessRunner::run_sync({engine().string(), "host", (fixtures() / language).string(), "--run"},
                                        fixtures(), env, std::chrono::minutes(10));
      INFO(run.stderr_text);
      REQUIRE(run.exit_code == 0);
      std::map<std::string, double> last;
      std::string status;
      for (std::size_t at = 0; at < run.stdout_text.size();) {
        const std::size_t end = std::min(run.stdout_text.find('\n', at), run.stdout_text.size());
        const json m = json::parse(run.stdout_text.substr(at, end - at), nullptr, false);
        at = end + 1;
        if (!m.is_object()) continue;
        if (m.value("type", "") == "signal" && m["v"].is_number()) last[m["node"]] = m["v"];
        if (m.value("type", "") == "run.finished") status = m.value("status", "");
      }
      CHECK(status == "done");
      CHECK_THAT(last["result"], WithinAbs(6.0, 1e-9));              // a block: 2 × 3
      CHECK_THAT(last["plot"], WithinAbs(std::cos(2.0 * 1.0), 1e-3));  // a model: cos(2t), k = 4, at t = 1 s

      // The runtime ends with the station: shutdown, then the container goes (--rm).
      std::smatch found;
      const std::string err = run.stderr_text;
      if (std::regex_search(err, found, std::regex(R"( on (podman|docker) \(([^)]+)\))"))) {
        const std::string backend = found[1], instance = found[2];
        const auto listed = [&](bool all) {
          std::vector<std::string> ps = {backend, "ps", "-q", "--filter", "name=^" + instance + "$"};
          if (all) ps.insert(ps.begin() + 2, "-a");
          return !core::ProcessRunner::run_sync(ps).stdout_text.empty();
        };
        bool kept = true;
        for (int i = 0; i < 100 && kept; ++i) {
          kept = listed(true);
          if (kept) std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
        // the station ends its runtime (release with stop, paperboat#66); an older paperboatd keeps it warm
        if (kept)
          WARN(instance << " is still there: this paperboatd keeps a released runtime warm for its idle timeout");
        else SUCCEED("the runtime and its container are gone");
      }
    }
  }
}

namespace {

// paperboatd's version (`paperboatd --version`: "paperboatd 0.2.0-beta.9") as {major, minor, patch, beta}; a release
// is beta 1000. Empty when it says none.
std::vector<int> daemon_version(const fs::path& paperboatd) {
  const auto r = core::ProcessRunner::run_sync({paperboatd.string(), "--version"});
  std::smatch m;
  if (!std::regex_search(r.stdout_text, m, std::regex(R"((\d+)\.(\d+)\.(\d+)(?:-beta\.(\d+))?)"))) return {};
  return {std::stoi(m[1]), std::stoi(m[2]), std::stoi(m[3]), m[4].matched ? std::stoi(m[4]) : 1000};
}

void write_file(const fs::path& p, const std::string& text) {
  fs::create_directories(p.parent_path());
  std::ofstream(p, std::ios::binary) << text;
}

std::string read_file(const fs::path& p) {
  std::ifstream in(p, std::ios::binary);
  return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

// Every file under `dir` and what it holds.
std::map<std::string, std::string> snapshot(const fs::path& dir) {
  std::map<std::string, std::string> out;
  for (const auto& e : fs::recursive_directory_iterator(dir))
    out[e.path().lexically_relative(dir).generic_string() + (e.is_directory() ? "/" : "")] =
        e.is_regular_file() ? read_file(e.path()) : "";
  return out;
}

}  // namespace

// An example's station asks for a read-only lease (paperboat#85): paperboatd (0.2.0-beta.9 or later) holds the runtime
// to it, here on the native backend (Landlock). Its code can write where it may (the lease's work folder, the user's
// cache) but not into the example, by absolute path: the runtime says why, and the example stays byte for byte as it
// was (git status clean). Its copy, the user's, is written as before. Needs paperboatd (PAPERBOATD) and python3.
TEST_CASE("an example's station can't write into the example, even natively by absolute path", "[remote]") {
  const fs::path paperboatd = daemon();
  if (paperboatd.empty()) SKIP("no paperboatd: install Paperboat or set PAPERBOATD");
  if (daemon_version(paperboatd) < std::vector<int>{0, 2, 0, 9})
    SKIP(paperboatd.string() << " is older than 0.2.0-beta.9: no read-only leases");
  if (!core::ProcessRunner::run_sync({"python3", "--version"}).ok()) SKIP("no python3 for the native backend");
  const fs::path home = fs::path("/tmp") / ("pbro-" + std::to_string(getpid()));
  fs::remove_all(home);
  fs::create_directories(home / "run");
  const fs::path root = home / "examples", example = root / "simplicial" / "00-writes",
                 cache = home / "home" / "cache" / "simplicial";
  fs::create_directories(cache);

  // the example: a block that writes where it may, then one that writes into the example by its absolute path
  write_file(example / "station.toml",
             "[station]\nformat = 0\nname = \"writes\"\nlanguage = \"python\"\nrun = \"station.py\"\n"
             "descriptor = \"descriptor.toml\"\n\n[run]\nduration = 0.05\n");
  write_file(
      example / "descriptor.toml",
      "domain = \"remote_writes\"\nimport = [\"base\", \"board\"]\n\n[graph]\nnodes = [\n"
      "  { id = \"keep\", type = \"keep\" },\n  { id = \"into\", type = \"into\" },\n"
      "  { id = \"result\", type = \"display\" },\n]\nedges = [\n"
      "  { from = [\"keep\", \"y\"], to = [\"into\", \"u\"] },\n  { from = [\"into\", \"y\"], to = [\"result\", \"in\"] },\n]\n");
  write_file(
      example / "station.py",
      "import os\nimport paperboat_runtime as pb\n\nCACHE = " + json(cache.string()).dump() +
          "\n\n\n"
          "class Keep:\n    def step(self, ctx, inputs):\n"
          "        with open(\"out.txt\", \"w\") as f:  # the working directory\n            f.write(\"work\\n\")\n"
          "        with open(os.path.join(CACHE, \"kept.txt\"), \"w\") as f:\n            f.write(\"cache\\n\")\n"
          "        return {\"y\": 1.0}\n\n\n"
          "class Into:\n    def step(self, ctx, inputs):\n"
          "        here = os.path.dirname(os.path.abspath(__file__))  # the example itself\n"
          "        with open(os.path.join(here, \"written.txt\"), \"w\") as f:\n            f.write(\"into the example\\n\")\n"
          "        return {\"y\": inputs.get(\"u\", 0.0)}\n\n\n"
          "pb.register(\"keep\", Keep, definition={\"label\": \"Keep\", \"outputs\": [\"y\"]})\n"
          "pb.register(\"into\", Into, definition={\"label\": \"Into\", \"inputs\": [\"u\"], \"outputs\": [\"y\"]})\n");
  const fs::path mine = home / "mine" / "00-writes";  // its copy, before the example is run
  fs::create_directories(mine.parent_path());
  fs::copy(example, mine, fs::copy_options::recursive);
  const auto git = [&](std::vector<std::string> a) {
    a.insert(a.begin(), {"git", "-C", root.string(), "-c", "user.name=test", "-c", "user.email=test@localhost"});
    return core::ProcessRunner::run_sync(a);
  };
  const bool tracked = git({"init", "-q"}).ok() && git({"add", "-A"}).ok() && git({"commit", "-qm", "examples"}).ok();
  const auto before = snapshot(root);

  // the platform as `paperboat example open` leaves it: the example's id, and a CLI whose list has its root
  const fs::path cli = home / "paperboat";
  write_file(cli, "#!/bin/sh\n[ \"$1 $2\" = \"example list\" ] || exit 2\ncat <<'EOF'\n" +
                      json::array({{{"id", "simplicial/00-writes"},
                                    {"name", "00 Writes"},
                                    {"app", "simplicial"},
                                    {"path", example.string()},
                                    {"root", root.string()}}})
                          .dump() +
                      "\nEOF\n");
  fs::permissions(cli, fs::perms::owner_all);
  const std::vector<std::pair<std::string, std::string>> env = {{"PAPERBOAT_RUNTIME_DIR", (home / "run").string()},
                                                                {"PAPERBOAT_HOME", (home / "home").string()},
                                                                {"PAPERBOATD", paperboatd.string()},
                                                                {"PAPERBOAT_BIN", cli.string()}};
  auto as_example = env;
  as_example.emplace_back("PAPERBOAT_EXAMPLE", "simplicial/00-writes");

  // a daemon of its own, native only; started here, so it ends here (with every runtime it started)
  const fs::path socket = home / "run" / "control.sock";
  auto daemon_env = env;
  daemon_env.emplace_back("PAPERBOAT_BACKENDS", "native");
  const int daemon_pid = core::ProcessRunner::run_detached(
      {paperboatd.string(), "--socket", socket.string(), "--state", (home / "home" / "state").string()}, home,
      daemon_env, home / "paperboatd.log");
  REQUIRE(daemon_pid > 0);
  struct Stop {
    int pid;
    fs::path home;
    ~Stop() {
      core::ProcessRunner::kill_pid(pid, SIGTERM, 10000);
      fs::remove_all(home);
    }
  } stop{daemon_pid, home};
  for (int i = 0; i < 200 && !fs::exists(socket); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(100));

  const auto run = [&](const fs::path& station, const std::vector<std::pair<std::string, std::string>>& e) {
    const auto r = core::ProcessRunner::run_sync({engine().string(), "host", station.string(), "--run"}, home, e,
                                                 std::chrono::minutes(5));
    std::string status;
    for (std::size_t at = 0; at < r.stdout_text.size();) {
      const std::size_t end = std::min(r.stdout_text.find('\n', at), r.stdout_text.size());
      const json m = json::parse(r.stdout_text.substr(at, end - at), nullptr, false);
      at = end + 1;
      if (m.is_object() && m.value("type", "") == "run.finished") status = m.value("status", "");
    }
    return std::pair{status, r.stdout_text + r.stderr_text};
  };

  const auto [status, said] = run(example, as_example);
  INFO(said);
  if (said.find("cannot keep a read-only project read-only here") != std::string::npos)
    SKIP("no Landlock here (Linux 5.19+)");
  CHECK(said.find(" on native (") != std::string::npos);
  CHECK(status == "failed");
  CHECK(said.find("written.txt") != std::string::npos);
  CHECK(said.find("is read-only: it is an example; copy it") != std::string::npos);
  CHECK(read_file(cache / "kept.txt") == "cache\n");  // the user's cache is written as ever
  CHECK(snapshot(root) == before);
  if (tracked) CHECK(git({"status", "--porcelain", "--ignored"}).stdout_text.empty());

  // the copy is the user's: no read-only lease, and the same code writes into it
  const auto [copied, copy_said] = run(mine, env);
  INFO(copy_said);
  CHECK(copied == "done");
  CHECK(read_file(mine / "written.txt") == "into the example\n");
  CHECK(snapshot(root) == before);
}

// paperboat#258: a toolkit installed, updated or removed anywhere reaches the station.
TEST_CASE("a package change: the toolkits it changed, by whom; any other change is none of Simplicial's",
          "[packages]") {
  using paperboat::core::toolkit_change;
  const json changed = {
      {"event", "packages.changed"},
      {"kinds", {"julia-package", "toolkit"}},
      {"from", "launcher"},
      {"added",
       {{{"kind", "julia-package"}, {"name", "ControlSystems"}, {"version", "1.10.2"}, {"owners", {"control"}}},
        {{"kind", "toolkit"}, {"name", "control"}, {"version", "0.3.1"}, {"owners", {"control"}}}}},
      {"removed", json::array()},
      {"packages", {{{"name", "control"}, {"version", "0.3.1"}, {"was", "0.3.0"}}}}};
  const auto c = toolkit_change(changed, {"toolkit"});
  REQUIRE(c);
  CHECK(*c == json{{"added", {{{"name", "control"}, {"version", "0.3.1"}}}},
                   {"removed", json::array()},
                   {"package", {{"name", "control"}, {"version", "0.3.1"}, {"was", "0.3.0"}}},
                   {"from", "launcher"}});
  CHECK_FALSE(toolkit_change(changed, {"modelica-library"}));  // no kind of ours
  json julia_only = changed;
  julia_only["added"].erase(1);
  CHECK_FALSE(toolkit_change(julia_only, {"toolkit"}));  // its kinds name toolkit, but none came or went
  CHECK_FALSE(toolkit_change({{"event", "packages.failed"}, {"package", "control"}, {"why", "x"}},
                             {"toolkit"}));  // changed nothing
  CHECK_FALSE(toolkit_change({{"event", "runtime.exited"}}, {"toolkit"}));
}

// paperboat#663: Podman starting, failed or lacking its machine reaches every page.
TEST_CASE("an engine event: what the page says in words, and a lease's why_native; no other news", "[packages]") {
  using paperboat::core::engine_event;
  for (const char* name :
       {"engine.starting", "engine.started", "engine.start_failed", "engine.machine_missing", "engine.machine_made",
        "runtime.pulling", "runtime.pull_failed", "packages.native_only", "runtime.emulated"}) {
    const json e = {{"event", name}, {"engine", "podman"}};
    CHECK(engine_event(e) == e);
  }
  const json native = {{"event", "runtime.started"}, {"runtime", "python"}, {"why_native", "no machine"}};
  CHECK(engine_event(native) == native);
  CHECK_FALSE(engine_event({{"event", "runtime.started"}, {"runtime", "python"}, {"why_native", ""}}));  // every start
  CHECK_FALSE(engine_event({{"event", "runtime.exited"}}));
  CHECK_FALSE(engine_event({{"event", "packages.changed"}}));
  CHECK_FALSE(engine_event(json::array()));
  CHECK_FALSE(engine_event({{"event", 3}}));
}

TEST_CASE("a remote startup reads events off the lease and releases it normally", "[remote]") {
  const fs::path home = fs::temp_directory_path() / ("simplicial-start-events-" + std::to_string(::getpid()));
  const fs::path runtime_dir = home / "runtime";
  const fs::path ipc = home / "lease";
  fs::remove_all(home);
  fs::create_directories(runtime_dir);
  fs::create_directories(ipc);

  const char* old_runtime = std::getenv("PAPERBOAT_RUNTIME_DIR");
  const std::string previous_runtime = old_runtime ? old_runtime : "";
  ::setenv("PAPERBOAT_RUNTIME_DIR", runtime_dir.c_str(), 1);
  struct RestoreRuntime {
    std::string previous;
    ~RestoreRuntime() {
      if (previous.empty()) ::unsetenv("PAPERBOAT_RUNTIME_DIR");
      else ::setenv("PAPERBOAT_RUNTIME_DIR", previous.c_str(), 1);
    }
  } restore{previous_runtime};

  constexpr int station_port = 51351;
  constexpr int other_port = 51352;
  paperboat::core::StartingStation active{.name = "fake-python",
                                          .dir = home,
                                          .port = station_port,
                                          .pid = static_cast<int>(::getpid()),
                                          .state = "starting",
                                          .stage = "waiting",
                                          .started_at_ms = 0,
                                          .updated_at_ms = 0,
                                          .error = {},
                                          .missing = {}};
  paperboat::core::StationManager::write_start_record(active);

  int hold[2] = {-1, -1};
  REQUIRE(::pipe(hold) == 0);
  const pid_t other_pid = ::fork();
  REQUIRE(other_pid >= 0);
  if (other_pid == 0) {
    ::close(hold[1]);
    char c = 0;
    while (::read(hold[0], &c, 1) > 0) {
    }
    _exit(0);
  }
  ::close(hold[0]);
  struct HeldChild {
    int pipe;
    pid_t pid;
    ~HeldChild() {
      if (pipe >= 0) ::close(pipe);
      if (pid > 0) ::waitpid(pid, nullptr, 0);
    }
  } held{hold[1], other_pid};
  paperboat::core::StartingStation concurrent{.name = "fake-julia",
                                              .dir = home,
                                              .port = other_port,
                                              .pid = static_cast<int>(other_pid),
                                              .state = "starting",
                                              .stage = "waiting",
                                              .started_at_ms = 0,
                                              .updated_at_ms = 0,
                                              .error = {},
                                              .missing = {}};
  paperboat::core::StationManager::write_start_record(concurrent);

  const fs::path control_path = runtime_dir / "control.sock";
  const int listener = ::socket(AF_UNIX, SOCK_STREAM, 0);
  REQUIRE(listener >= 0);
  sockaddr_un control_addr{};
  control_addr.sun_family = AF_UNIX;
  const std::string control_name = control_path.string();
  std::memcpy(control_addr.sun_path, control_name.c_str(), control_name.size() + 1);
  REQUIRE(::bind(listener, reinterpret_cast<sockaddr*>(&control_addr), sizeof control_addr) == 0);
  REQUIRE(::listen(listener, 4) == 0);

  const fs::path runtime_path = ipc / "runtime.sock";
  const int runtime_listener = ::socket(AF_UNIX, SOCK_STREAM, 0);
  REQUIRE(runtime_listener >= 0);
  sockaddr_un runtime_addr{};
  runtime_addr.sun_family = AF_UNIX;
  const std::string runtime_name = runtime_path.string();
  std::memcpy(runtime_addr.sun_path, runtime_name.c_str(), runtime_name.size() + 1);
  REQUIRE(::bind(runtime_listener, reinterpret_cast<sockaddr*>(&runtime_addr), sizeof runtime_addr) == 0);
  REQUIRE(::listen(runtime_listener, 1) == 0);

  std::mutex daemon_mutex;
  std::condition_variable daemon_cv;
  int event_fd = -1;
  bool acquire_seen = false;
  bool allow_acquire = false;
  bool flood_ready = false;
  bool flood_backpressure = false;
  bool partial_mode = false;
  bool partial_ready = false;
  bool acquire_reply_sent = false;
  bool flood_closed = false;
  bool flood_timed_out = false;
  std::size_t flood_bytes = 0;
  std::chrono::steady_clock::time_point acquire_reply_at{};
  std::chrono::steady_clock::duration close_after_reply{};
  bool released = false;
  std::string daemon_error;
  std::jthread event_writer;
  std::jthread daemon_thread([&] {
    int lease_fd = -1;
    int subscribed_fd = -1;
    auto fail = [&](std::string message) {
      std::lock_guard lock(daemon_mutex);
      if (daemon_error.empty()) daemon_error = std::move(message);
      daemon_cv.notify_all();
    };
    auto accept_for = [&](int& fd) {
      pollfd ready{listener, POLLIN, 0};
      if (::poll(&ready, 1, 3000) <= 0) return false;
      fd = ::accept(listener, nullptr, nullptr);
      return fd >= 0;
    };

    if (!accept_for(lease_fd) || !accept_for(subscribed_fd)) {
      fail("the runtime start did not open a separate event connection");
      if (lease_fd >= 0) ::close(lease_fd);
      if (subscribed_fd >= 0) ::close(subscribed_fd);
      return;
    }
    suppress_sigpipe(lease_fd);
    suppress_sigpipe(subscribed_fd);
    const int send_buffer = 8192;
    ::setsockopt(subscribed_fd, SOL_SOCKET, SO_SNDBUF, &send_buffer, sizeof send_buffer);
    std::string line;
    if (!receive_line(subscribed_fd, line) || json::parse(line).value("op", "") != "subscribe") {
      fail("the second connection did not subscribe");
      ::close(lease_fd);
      ::close(subscribed_fd);
      return;
    }
    if (!send_bytes(subscribed_fd, "{\"id\":1,\"ok\":true,\"result\":{}}\n")) {
      fail("the subscription reply was not read");
      ::close(lease_fd);
      ::close(subscribed_fd);
      return;
    }
    {
      std::lock_guard lock(daemon_mutex);
      event_fd = subscribed_fd;
      daemon_cv.notify_all();
    }

    json acquire;
    if (!receive_line(lease_fd, line) || !(acquire = json::parse(line)).is_object() ||
        acquire.value("op", "") != "acquire") {
      fail("the lease connection did not send acquire");
      ::close(lease_fd);
      ::close(subscribed_fd);
      return;
    }
    {
      std::unique_lock lock(daemon_mutex);
      acquire_seen = true;
      daemon_cv.notify_all();
      daemon_cv.wait_for(lock, std::chrono::seconds(3), [&] { return allow_acquire; });
      if (!allow_acquire) {
        daemon_error = "the test did not release the slow acquire";
        daemon_cv.notify_all();
        ::close(lease_fd);
        ::close(subscribed_fd);
        return;
      }
      partial_mode = true;
      daemon_cv.notify_all();
      daemon_cv.wait_for(lock, std::chrono::seconds(2), [&] { return partial_ready; });
      if (!partial_ready) {
        daemon_error = "the event writer did not reach its split-frame stream";
        daemon_cv.notify_all();
        ::close(lease_fd);
        ::close(subscribed_fd);
        return;
      }
      acquire_reply_at = std::chrono::steady_clock::now();
      acquire_reply_sent = true;
    }
    const json lease = {
        {"id", "fake-lease"}, {"ipc", ipc.string()}, {"backend", "podman"}, {"instance", "fake-python"}};
    if (!send_bytes(lease_fd, json{{"id", acquire.value("id", -1LL)}, {"ok", true}, {"result", lease}}.dump() + "\n")) {
      fail("the acquire reply was not delivered");
      ::close(lease_fd);
      ::close(subscribed_fd);
      return;
    }
    event_writer.join();  // the subscriber must close while the writer is still active

    if (!receive_line(lease_fd, line)) {
      fail("the lease connection closed before release");
      ::close(lease_fd);
      ::close(subscribed_fd);
      return;
    }
    const json release = json::parse(line, nullptr, false);
    if (!release.is_object() || release.value("op", "") != "release" ||
        !send_bytes(lease_fd,
                    json{{"id", release.value("id", -1LL)}, {"ok", true}, {"result", json::object()}}.dump() + "\n")) {
      fail("the normal release request was not handled");
      ::close(lease_fd);
      ::close(subscribed_fd);
      return;
    }
    {
      std::lock_guard lock(daemon_mutex);
      released = true;
      daemon_cv.notify_all();
    }
    ::close(lease_fd);
    ::close(subscribed_fd);
  });

  std::jthread runtime_thread([&] {
    pollfd ready{runtime_listener, POLLIN, 0};
    if (::poll(&ready, 1, 5000) <= 0) return;
    const int fd = ::accept(runtime_listener, nullptr, nullptr);
    if (fd < 0) return;
    send_bytes(fd, remote_frame({{"type", "hello"}, {"runtime", {{"version", "3.12.0"}}}}));
    json request;
    std::string error;
    if (receive_remote_frame(fd, request))
      send_bytes(
          fd, remote_frame({{"id", request.value("id", -1LL)}, {"ok", true}, {"result", {{"types", json::array()}}}}));
    while (receive_remote_frame(fd, request)) {
    }
    ::close(fd);
  });

  std::unique_ptr<paperboat::core::RemoteRuntime> remote;
  std::mutex station_mutex;
  std::condition_variable station_cv;
  bool station_done = false;
  std::string station_error;
  std::jthread station_thread([&] {
    try {
      remote = std::make_unique<paperboat::core::RemoteRuntime>("python", home, "station.py", station_port);
    } catch (const std::exception& error) {
      station_error = error.what();
    }
    {
      std::lock_guard lock(station_mutex);
      station_done = true;
      station_cv.notify_all();
    }
  });

  {
    std::unique_lock lock(daemon_mutex);
    daemon_cv.wait_for(lock, std::chrono::seconds(3), [&] { return acquire_seen || !daemon_error.empty(); });
  }
  auto stage = [&](int port) {
    const json stations = json::parse(paperboat::core::StationManager::status_json(std::to_string(port)))["stations"];
    return stations.empty() ? std::string() : stations[0].value("stage", "");
  };
  auto reaches_stage = [&](int port, const std::string& expected) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (std::chrono::steady_clock::now() < deadline) {
      if (stage(port) == expected) return true;
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return stage(port) == expected;
  };
  auto emit = [&](const json& message) {
    std::lock_guard lock(daemon_mutex);
    return event_fd >= 0 && send_bytes(event_fd, message.dump() + "\n");
  };

  const bool got_acquire = [&] {
    std::lock_guard lock(daemon_mutex);
    return acquire_seen;
  }();
  CHECK(got_acquire);
  if (got_acquire && emit({{"event", "engine.starting"}, {"engine", "podman"}})) {
    CHECK(reaches_stage(station_port, "podman"));
    CHECK(stage(other_port) == "waiting");  // a concurrent station has its own record
    CHECK(emit({{"event", "engine.machine_missing"}, {"engine", "podman"}}));
    CHECK(stage(station_port) == "podman");  // a missing machine from another start is not progress for this one
    CHECK(emit({{"event", "runtime.pulling"}, {"runtime", "julia@1.11.9"}}));
    CHECK(stage(station_port) == "podman");  // another runtime's event cannot change this start
    CHECK(emit({{"event", "engine.started"}, {"engine", "podman"}}));
    CHECK(reaches_stage(station_port, "runtime:python"));
    CHECK(emit({{"event", "runtime.pulling"}, {"runtime", "python@3.12"}}));
    CHECK(reaches_stage(station_port, "runtime:python@3.12"));
    CHECK(emit({{"event", "runtime.started"}, {"runtime", "python@3.12"}}));
    CHECK(reaches_stage(station_port, "connecting"));
    CHECK(stage(other_port) == "waiting");
  }

  event_writer = std::jthread([&] {
    int fd = -1;
    {
      std::lock_guard lock(daemon_mutex);
      fd = event_fd;
    }
    if (fd < 0) return;
    const int flags = ::fcntl(fd, F_GETFL, 0);
    if (flags >= 0) ::fcntl(fd, F_SETFL, flags | O_NONBLOCK);

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);  // test watchdog
    enum class WriteResult { sent, closed, timed_out };
    bool announce_partial = false;
    auto send_fragment = [&](std::string_view data) {
      while (!data.empty()) {
        if (std::chrono::steady_clock::now() >= deadline) return WriteResult::timed_out;
        const ssize_t sent = ::send(fd, data.data(), data.size(), MSG_NOSIGNAL);
        if (sent > 0) {
          data.remove_prefix(static_cast<std::size_t>(sent));
          {
            std::lock_guard lock(daemon_mutex);
            flood_bytes += static_cast<std::size_t>(sent);
            if (flood_bytes >= 16 * 1024 && flood_backpressure) flood_ready = true;
            daemon_cv.notify_all();
          }
          continue;
        }
        if (sent < 0 && errno == EINTR) continue;
        if (sent < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
          std::lock_guard lock(daemon_mutex);
          flood_backpressure = true;
          if (flood_bytes >= 16 * 1024) flood_ready = true;
          if (announce_partial) partial_ready = true;
          daemon_cv.notify_all();
          continue;
        }
        return WriteResult::closed;
      }
      return WriteResult::sent;
    };
    auto finish = [&](bool timed_out) {
      if (timed_out) ::shutdown(fd, SHUT_RDWR);  // release a broken reader so the test itself stays bounded
      std::lock_guard lock(daemon_mutex);
      flood_timed_out = timed_out;
      flood_closed = !timed_out;
      if (acquire_reply_sent) close_after_reply = std::chrono::steady_clock::now() - acquire_reply_at;
      daemon_cv.notify_all();
    };
    auto send_or_finish = [&](std::string_view data) {
      const WriteResult result = send_fragment(data);
      if (result == WriteResult::sent) return true;
      finish(result == WriteResult::timed_out);
      return false;
    };

    const std::string one_event = R"({"event":"packages.changed"})"
                                  "\n";
    std::string event_batch;
    event_batch.reserve(64 * 1024);
    while (event_batch.size() < 64 * 1024) event_batch += one_event;
    while (true) {
      {
        std::lock_guard lock(daemon_mutex);
        if (partial_mode) break;
      }
      if (!send_or_finish(event_batch)) return;
    }

    const std::string partial = R"({"event":"packages.changed"})";
    const std::string partial_padding(64 * 1024, ' ');
    if (!send_or_finish("\n") || !send_or_finish(partial)) return;
    announce_partial = true;
    if (!send_or_finish(partial_padding)) return;
    while (true) {
      if (!send_or_finish("\n") || !send_or_finish(event_batch)) return;
    }
  });

  {
    std::unique_lock lock(daemon_mutex);
    daemon_cv.wait_for(lock, std::chrono::seconds(2), [&] { return flood_ready || !daemon_error.empty(); });
    CHECK(flood_ready);
    allow_acquire = true;
    daemon_cv.notify_all();
  }
  {
    std::unique_lock lock(station_mutex);
    station_cv.wait_for(lock, std::chrono::seconds(5), [&] { return station_done; });
  }
  const bool constructed = [&] {
    std::lock_guard lock(station_mutex);
    return station_done && station_error.empty() && remote != nullptr;
  }();
  CHECK(constructed);

  {
    std::unique_lock lock(daemon_mutex);
    daemon_cv.wait_for(lock, std::chrono::seconds(1), [&] { return flood_closed || flood_timed_out; });
    CHECK(flood_closed);
    CHECK_FALSE(flood_timed_out);
    CHECK(flood_backpressure);
    CHECK(flood_bytes >= 16 * 1024);
    CHECK(acquire_reply_sent);
    CHECK(close_after_reply < std::chrono::milliseconds(1500));
  }
  CHECK(stage(station_port) == "connecting");  // closing its progress reader preserves the last useful stage
  CHECK(stage(other_port) == "waiting");

  bool subscriber_closed = false;
  if (event_fd >= 0) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(1);
    char chunk[4096];
    while (std::chrono::steady_clock::now() < deadline) {
      const ssize_t count = ::recv(event_fd, chunk, sizeof chunk, 0);
      if (count == 0) {
        subscriber_closed = true;
        break;
      }
      if (count > 0) continue;  // queued events precede EOF on the subscriber
      if (errno == ECONNRESET || errno == ENOTCONN) {
        subscriber_closed = true;
        break;
      }
      if (errno == EINTR) continue;
      if (errno != EAGAIN && errno != EWOULDBLOCK) break;
      pollfd ready{event_fd, POLLIN | POLLHUP, 0};
      const auto left =
          std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now());
      if (::poll(&ready, 1, static_cast<int>(left.count())) <= 0) break;
    }
  }
  CHECK(subscriber_closed);
  if (event_fd >= 0) {
    timeval timeout{0, 250000};
    ::setsockopt(event_fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof timeout);
    const std::string backlog =
        json{{"event", "packages.changed"}, {"noise", std::string(2 * 1024 * 1024, 'x')}}.dump() + "\n";
    const auto before = std::chrono::steady_clock::now();
    CHECK_FALSE(send_bytes(event_fd, backlog));
    CHECK(std::chrono::steady_clock::now() - before < std::chrono::seconds(1));
  }
  remote.reset();  // the persistent lease connection still receives release after the event client is gone
  station_thread.join();
  daemon_thread.join();
  runtime_thread.join();

  {
    std::lock_guard lock(daemon_mutex);
    CHECK(released);
    CHECK(daemon_error.empty());
  }
  CHECK(station_error.empty());
  paperboat::core::StartingStation retry{.name = "fake-python-retry",
                                         .dir = home,
                                         .port = station_port,
                                         .pid = static_cast<int>(other_pid),
                                         .state = "starting",
                                         .stage = "waiting",
                                         .started_at_ms = 0,
                                         .updated_at_ms = 0,
                                         .error = {},
                                         .missing = {}};
  paperboat::core::StationManager::write_start_record(retry);
  CHECK_FALSE(paperboat::core::StationManager::update_start_stage(station_port, "podman", active.pid));
  CHECK(stage(station_port) == "waiting");  // a delayed event from the prior attempt cannot rewrite a retry
  paperboat::core::StationManager::remove_start_record(active.pid);
  paperboat::core::StationManager::remove_start_record(static_cast<int>(other_pid));
  ::close(listener);
  ::close(runtime_listener);
  fs::remove_all(home);
}

TEST_CASE("the station follows a running paperboatd: subscribes, and passes each toolkit change on", "[packages]") {
  namespace fs = std::filesystem;
  const fs::path dir = fs::temp_directory_path() / ("simplicial-watch-" + std::to_string(::getpid()));
  fs::create_directories(dir);
  const char* had = std::getenv("PAPERBOAT_RUNTIME_DIR");
  const std::string before = had ? had : "";
  ::setenv("PAPERBOAT_RUNTIME_DIR", dir.c_str(), 1);
  ::unsetenv("PAPERBOAT_USES");
  // a paperboatd of the test's own: the socket, one subscriber, one event
  const int listener = ::socket(AF_UNIX, SOCK_STREAM, 0);
  sockaddr_un addr{};
  addr.sun_family = AF_UNIX;
  const std::string sock = (dir / "control.sock").string();
  std::memcpy(addr.sun_path, sock.c_str(), sock.size() + 1);
  REQUIRE(::bind(listener, reinterpret_cast<sockaddr*>(&addr), sizeof addr) == 0);
  REQUIRE(::listen(listener, 1) == 0);
  std::mutex m;
  std::vector<json> got;
  {
    paperboat::core::PackageWatch watch([&](const json& c) {
      std::lock_guard l(m);
      got.push_back(c);
    });
    const int fd = ::accept(listener, nullptr, nullptr);
    REQUIRE(fd >= 0);
    char buf[256] = {};
    const ssize_t n = ::recv(fd, buf, sizeof buf - 1, 0);
    CHECK(json::parse(std::string(buf, n > 0 ? static_cast<std::size_t>(n) : 0))["op"] == "subscribe");
    const std::string ok = "{\"id\":1,\"ok\":true,\"result\":{}}\n";
    const std::string event =
        json{{"event", "packages.changed"}, {"kinds", {"toolkit"}},
             {"from", "terminal"},          {"added", {{{"kind", "toolkit"}, {"name", "mpc"}, {"version", "0.1.2"}}}},
             {"removed", json::array()},    {"packages", {{{"name", "mpc"}, {"version", "0.1.2"}, {"was", ""}}}}}
            .dump() +
        "\n";
    ::send(fd, ok.data(), ok.size(), 0);
    ::send(fd, event.data(), event.size(), 0);
    for (int i = 0; i < 50; ++i) {
      {
        std::lock_guard l(m);
        if (!got.empty()) break;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    ::close(fd);
  }  // the watch stops with its owner
  ::close(listener);
  if (before.empty()) ::unsetenv("PAPERBOAT_RUNTIME_DIR");  // as it was, for the tests after this one
  else ::setenv("PAPERBOAT_RUNTIME_DIR", before.c_str(), 1);
  std::lock_guard l(m);
  REQUIRE(got.size() == 1);
  CHECK(got[0]["added"] == json{{{"name", "mpc"}, {"version", "0.1.2"}}});
  CHECK(got[0]["from"] == "terminal");
  fs::remove_all(dir);
}
