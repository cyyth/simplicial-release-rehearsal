#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <csignal>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <optional>
#include <string>
#include <thread>
#include <vector>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#include "paperboat/core/examples.hpp"
#include "paperboat/core/station_manager.hpp"
#include "paperboat/core/process.hpp"
#include "paperboat/toolkit/installer.hpp"
#include "paperboat/toolkit/platform.hpp"
#ifdef PAPERBOAT_HAS_OPENCV
#include "paperboat/toolkit/opencv.hpp"
#endif
#include "../tools/paperboat_tui.hpp"
#include "stand_in_paperboat.hpp"
#include <nlohmann/json.hpp>

using Catch::Matchers::ContainsSubstring;
namespace core = paperboat::core;
namespace tk = paperboat::toolkit;
namespace fs = std::filesystem;

TEST_CASE("ProcessRunner sync execution captures exit code and output") {
  auto res = core::ProcessRunner::run_sync({"echo", "hello", "paperboat"});
  CHECK(res.ok());
  CHECK(res.exit_code == 0);
  CHECK_THAT(res.stdout_text, ContainsSubstring("hello paperboat"));

  auto err_res = core::ProcessRunner::run_sync({"sh", "-c", "echo 'failed' >&2; exit 42"});
  CHECK_FALSE(err_res.ok());
  CHECK(err_res.exit_code == 42);
  CHECK_THAT(err_res.stderr_text, ContainsSubstring("failed"));
}

TEST_CASE("ProcessRunner sync timeout kills hanging command") {
  auto start = std::chrono::steady_clock::now();
  auto res = core::ProcessRunner::run_sync({"sleep", "10"}, {}, {}, std::chrono::milliseconds(150));
  auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start);

  CHECK(res.timed_out);
  CHECK(elapsed.count() < 2000);
}

TEST_CASE("ProcessRunner stream and detached runs pass cwd, env and output through") {
  const fs::path dir = fs::temp_directory_path() / "pb_process_test";
  fs::create_directories(dir);
  const std::vector<std::pair<std::string, std::string>> env{{"PB_PROBE", "on"}};

  // Lines per stream: CRLF trimmed, a tail with no newline still delivered.
  std::map<std::string, std::vector<std::string>> lines;
  core::ProcessRunner::run_stream(
      {"sh", "-c", "printf 'a\\r\\nb\\n'; printf 'e1\\n' >&2; printf \"$PB_PROBE $(pwd)\""}, dir, env,
      [&](std::string_view stream, std::string_view line) { lines[std::string(stream)].emplace_back(line); });
  CHECK(lines["stdout"] == std::vector<std::string>{"a", "b", "on " + fs::canonical(dir).string()});
  CHECK(lines["stderr"] == std::vector<std::string>{"e1"});

  // The exit code survives the pump reaping the child.
  CHECK(core::ProcessRunner::run_stream({"sh", "-c", "exit 0"}) == 0);
  CHECK(core::ProcessRunner::run_stream({"sh", "-c", "exit 3"}) == 3);

  const fs::path log = dir / "detached.log";
  fs::remove(log);
  const int pid =
      core::ProcessRunner::run_detached({"sh", "-c", "echo \"$PB_PROBE $(pwd)\"; echo err >&2"}, dir, env, log);
  REQUIRE(pid > 0);
  int status = 0;
  waitpid(pid, &status, 0);
  std::ifstream in(log);
  std::string a, b;
  std::getline(in, a);
  std::getline(in, b);
  CHECK(a == "on " + fs::canonical(dir).string());
  CHECK(b == "err");
  fs::remove_all(dir);
}

TEST_CASE("ProcessRunner is_alive correctly identifies active and dead pids") {
  CHECK(core::ProcessRunner::is_alive(getpid()));
  CHECK_FALSE(core::ProcessRunner::is_alive(9999999));
}

TEST_CASE("StationManager finds the process listening on a port, and its command line") {
  // a listening socket of our own, on a port the kernel picks
  const int sock = socket(AF_INET, SOCK_STREAM, 0);
  REQUIRE(sock >= 0);
  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  addr.sin_port = 0;
  REQUIRE(bind(sock, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0);
  REQUIRE(listen(sock, 1) == 0);
  socklen_t len = sizeof(addr);
  REQUIRE(getsockname(sock, reinterpret_cast<sockaddr*>(&addr), &len) == 0);
  const int port = ntohs(addr.sin_port);

  CHECK(core::StationManager::is_port_listening(port));
  CHECK(core::StationManager::find_pid_by_port(port) == getpid());
  CHECK_THAT(core::ProcessRunner::read_cmdline(getpid()), ContainsSubstring("paperboat_tests"));
  close(sock);
  CHECK(core::StationManager::find_pid_by_port(port) == 0);
}

TEST_CASE("StationManager port inspection and registry") {
  // Random high port should not be listening
  CHECK_FALSE(core::StationManager::is_port_listening(59483));

  // Runtime registry paths: paperboat's runtime dir (#97)
  const auto kept = [](const char* name) {
    const char* v = std::getenv(name);
    return v ? std::optional<std::string>(v) : std::nullopt;
  };
  const auto own = kept("PAPERBOAT_RUNTIME_DIR"), xdg = kept("XDG_RUNTIME_DIR");
  const fs::path run = fs::temp_directory_path() / ("pb-test-run-" + std::to_string(getpid()));
  unsetenv("PAPERBOAT_RUNTIME_DIR");
  setenv("XDG_RUNTIME_DIR", "/run/user/test", 1);
  CHECK(core::StationManager::runtime_dir() == fs::path("/run/user/test/paperboat"));
  setenv("PAPERBOAT_RUNTIME_DIR", run.c_str(), 1);
  CHECK(core::StationManager::runtime_dir() == run);
  CHECK(core::StationManager::runtime_record_path(51301) == run / "station-51301.json");

  // Register a mock running station
  core::RunningStation mock;
  mock.port = 59483;
  mock.pid = getpid();
  mock.engine = "test-engine";
  mock.domain = "test-domain";
  mock.cwd = fs::current_path();
  mock.executable = "test-bin";
  mock.ws_url = "ws://localhost:59483";
  mock.started_at = 123456789;

  core::StationManager::register_running_station(mock);
  const auto rec_path = core::StationManager::runtime_record_path(59483);
  CHECK(fs::is_regular_file(rec_path));

  // Unregister cleans up
  core::StationManager::unregister_running_station(59483);
  CHECK_FALSE(fs::exists(rec_path));
  CHECK((fs::status(run).permissions() & fs::perms::all) == fs::perms::owner_all);
  fs::remove_all(run);
  own ? setenv("PAPERBOAT_RUNTIME_DIR", own->c_str(), 1) : unsetenv("PAPERBOAT_RUNTIME_DIR");
  xdg ? setenv("XDG_RUNTIME_DIR", xdg->c_str(), 1) : unsetenv("XDG_RUNTIME_DIR");
}

TEST_CASE(
    "StationManager probes the station ports only without a runtime dir of its own: a sandbox sees its own stations (#301)") {
  const auto kept = [](const char* name) {
    const char* v = std::getenv(name);
    return v ? std::optional<std::string>(v) : std::nullopt;
  };
  const auto own = kept("PAPERBOAT_RUNTIME_DIR"), xdg = kept("XDG_RUNTIME_DIR");
  const fs::path tmp = fs::temp_directory_path() / ("pb-test-probe-" + std::to_string(getpid()));
  fs::remove_all(tmp);
  fs::create_directories(tmp);
  // something listening on a station port with no record: a station of the machine's, outside the sandbox
  const int sock = socket(AF_INET, SOCK_STREAM, 0);
  REQUIRE(sock >= 0);
  int port = 0;
  for (int p = 51301; p <= 51335 && !port; ++p) {
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons(static_cast<uint16_t>(p));
    if (bind(sock, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0) port = p;
  }
  if (port) {
    REQUIRE(listen(sock, 128) == 0);
    const auto listed = [&] {
      return std::ranges::count_if(core::StationManager::list_running_stations(),
                                   [&](const core::RunningStation& r) { return r.port == port; });
    };
    setenv("PAPERBOAT_RUNTIME_DIR", (tmp / "own").c_str(), 1);  // a sandbox's (scripts/sandbox.sh), a test's
    CHECK(listed() == 0);
    unsetenv("PAPERBOAT_RUNTIME_DIR");  // the user's own session: the fallback finds a station from before the registry
    setenv("XDG_RUNTIME_DIR", tmp.c_str(), 1);
    CHECK(listed() == 1);
  } else {
    WARN("every port 51301-51335 is taken: the probe isn't checked");
  }
  close(sock);
  fs::remove_all(tmp);
  own ? setenv("PAPERBOAT_RUNTIME_DIR", own->c_str(), 1) : unsetenv("PAPERBOAT_RUNTIME_DIR");
  xdg ? setenv("XDG_RUNTIME_DIR", xdg->c_str(), 1) : unsetenv("XDG_RUNTIME_DIR");
}

TEST_CASE("StationManager trusts only its own records, and lists only stations on this machine") {
  const auto kept = [](const char* name) {
    const char* v = std::getenv(name);
    return v ? std::optional<std::string>(v) : std::nullopt;
  };
  const auto own = kept("PAPERBOAT_RUNTIME_DIR"), xdg = kept("XDG_RUNTIME_DIR");
  const fs::path tmp = fs::temp_directory_path() / ("pb-test-records-" + std::to_string(getpid()));
  fs::remove_all(tmp);
  unsetenv("PAPERBOAT_RUNTIME_DIR");
  setenv("XDG_RUNTIME_DIR", tmp.c_str(), 1);

  // a station listening on a port of its own
  const int sock = socket(AF_INET, SOCK_STREAM, 0);
  REQUIRE(sock >= 0);
  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  REQUIRE(bind(sock, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0);
  REQUIRE(listen(sock, 128) == 0);  // each listing connects (is_port_listening) and nothing accepts
  socklen_t len = sizeof(addr);
  REQUIRE(getsockname(sock, reinterpret_cast<sockaddr*>(&addr), &len) == 0);
  core::RunningStation mock;
  mock.port = ntohs(addr.sin_port);
  mock.pid = getpid();
  const std::string file = "station-" + std::to_string(mock.port) + ".json";

  // written 0600 and ours; listed once
  core::StationManager::register_running_station(mock);
  const fs::path record = tmp / "paperboat" / file;
  REQUIRE(fs::is_regular_file(record));
  CHECK((fs::status(record).permissions() & fs::perms::all) == (fs::perms::owner_read | fs::perms::owner_write));
  auto listed = core::StationManager::list_running_stations();
  CHECK(std::ranges::count_if(listed, [&](const core::RunningStation& r) { return r.port == mock.port; }) == 1);
  // started from a .pst: the start record of the process that started it names the archive and its digest, from before
  // the host runs; the host's own record, with its unpacked folder, never does
  const fs::path package = tmp / "tiny.pst";
  const std::string package_sha256(64, 'a');
  CHECK((*std::ranges::find_if(listed, [&](const core::RunningStation& r) {
          return r.port == mock.port;
        })).package_path.empty());
  core::StartingStation start{.name = "tiny",
                              .dir = tmp / "stations" / "tiny",
                              .port = mock.port,
                              .pid = getpid(),
                              .state = "starting",
                              .stage = "waiting",
                              .error = {},
                              .package_path = package,
                              .package_sha256 = package_sha256};
  core::StationManager::write_start_record(start);
  listed = core::StationManager::list_running_stations();
  const auto running = std::ranges::find_if(listed, [&](const core::RunningStation& r) { return r.port == mock.port; });
  REQUIRE(running != listed.end());
  CHECK(running->package_path == package);
  CHECK(running->package_sha256 == package_sha256);
  start.state = "failed";  // a failed start has no station: its package is not the running one's
  core::StationManager::write_start_record(start);
  listed = core::StationManager::list_running_stations();
  CHECK(std::ranges::find_if(listed, [&](const core::RunningStation& r) {
          return r.port == mock.port;
        })->package_sha256.empty());
  core::StationManager::remove_start_record(start.pid);

  // another user's record there (a link to a root-owned file stands in) is neither read nor removed;
  // a half-written one of ours is pruned
  fs::create_symlink("/etc/passwd", tmp / "paperboat" / "station-1.json");
  {
    std::ofstream(tmp / "paperboat" / "station-2.json") << "{ half";
  }
  core::StationManager::list_running_stations();
  CHECK(fs::is_symlink(tmp / "paperboat" / "station-1.json"));
  CHECK_FALSE(fs::exists(tmp / "paperboat" / "station-2.json"));

  core::StationManager::unregister_running_station(mock.port);
  CHECK_FALSE(fs::exists(record));

  // only addresses on this machine: a remote ws_url (or one with userinfo, whose host is the part after
  // the @) is never written, and a record with one never listed
  for (const std::string remote :
       {"ws://10.0.0.9:9", "ws://127.0.0.1:1@evil.example:80/", "ws://localhost:1:2", "ws://[::1]:"}) {
    mock.ws_url = remote;
    core::StationManager::register_running_station(mock);
    {
      std::ifstream in(tmp / "paperboat" / file);
      CHECK(nlohmann::json::parse(in).value("ws_url", "") == "ws://localhost:" + std::to_string(mock.port));
    }
    {
      std::ofstream(tmp / "paperboat" / file)
          << nlohmann::json{{"port", mock.port}, {"pid", getpid()}, {"ws_url", remote}}.dump();
    }
    CHECK(std::ranges::none_of(core::StationManager::list_running_stations(),
                               [&](const core::RunningStation& r) { return r.port == mock.port; }));
    core::StationManager::unregister_running_station(mock.port);
  }
  // and the local ones, a path too, are kept
  for (const std::string& local : {"ws://127.0.0.1:" + std::to_string(mock.port) + "/__paperboat/share",
                                   "ws://[::1]:" + std::to_string(mock.port)}) {
    mock.ws_url = local;
    core::StationManager::register_running_station(mock);
    const auto found = core::StationManager::list_running_stations();
    CHECK(std::ranges::any_of(found,
                              [&](const core::RunningStation& r) { return r.port == mock.port && r.ws_url == local; }));
    core::StationManager::unregister_running_station(mock.port);
  }
  mock.ws_url.clear();

  // a planted link to a record of ours (the reviewer's case) is never followed: not listed, not removed
  {
    std::ofstream(tmp / "elsewhere.json") << "{\"port\": " << mock.port << ", \"pid\": " << getpid() << "}";
  }
  fs::create_symlink(tmp / "elsewhere.json", tmp / "paperboat" / "station-3.json");
  CHECK(std::ranges::none_of(core::StationManager::list_running_stations(),
                             [&](const core::RunningStation& r) { return r.port == mock.port; }));
  CHECK(fs::is_symlink(tmp / "paperboat" / "station-3.json"));

  // the record's temp file planted as a link to a file of ours: not followed, the file untouched
  const fs::path planted = record.string() + "." + std::to_string(getpid()) + ".tmp";
  {
    std::ofstream(tmp / "victim") << "keep";
  }
  fs::create_symlink(tmp / "victim", planted);
  core::StationManager::register_running_station(mock);
  {
    std::ifstream in(tmp / "victim");
    std::string got;
    std::getline(in, got);
    CHECK(got == "keep");
  }
  CHECK(fs::is_symlink(planted));
  fs::remove(planted);
  core::StationManager::unregister_running_station(mock.port);

  close(sock);
  fs::remove_all(tmp);
  own ? setenv("PAPERBOAT_RUNTIME_DIR", own->c_str(), 1) : unsetenv("PAPERBOAT_RUNTIME_DIR");
  xdg ? setenv("XDG_RUNTIME_DIR", xdg->c_str(), 1) : unsetenv("XDG_RUNTIME_DIR");
}

TEST_CASE("StationManager check_station validates missing vs valid descriptors") {
  auto non_existent = core::StationManager::check_station("/non/existent/path");
  CHECK_FALSE(non_existent.ok);
  CHECK_FALSE(non_existent.errors.empty());
}

TEST_CASE("StationManifest load_manifest validates schema and required fields") {
  const fs::path tmp_dir = fs::temp_directory_path() / "pb_test_manifest_val";
  std::error_code ec;
  fs::remove_all(tmp_dir, ec);
  fs::create_directories(tmp_dir, ec);

  // 1. Missing station.toml
  std::string err;
  auto m_missing = core::StationManager::load_manifest(tmp_dir, &err);
  CHECK_FALSE(m_missing.has_manifest);
  CHECK_THAT(err, ContainsSubstring("station.toml missing"));

  // 2. Unsupported format version (e.g. format = 99)
  {
    std::ofstream out(tmp_dir / "station.toml");
    out << "[station]\nformat = 99\nname = \"test\"\nlanguage = \"python\"\nrun = \"server.py\"\n";
  }
  err.clear();
  auto m_bad_ver = core::StationManager::load_manifest(tmp_dir, &err);
  CHECK_FALSE(m_bad_ver.has_manifest);
  CHECK_THAT(err, ContainsSubstring("unsupported station.toml format version 99"));

  // 3. Missing name
  {
    std::ofstream out(tmp_dir / "station.toml");
    out << "[station]\nformat = 0\nlanguage = \"python\"\nrun = \"server.py\"\n";
  }
  err.clear();
  auto m_no_name = core::StationManager::load_manifest(tmp_dir, &err);
  CHECK_FALSE(m_no_name.has_manifest);
  CHECK_THAT(err, ContainsSubstring("missing required field 'name'"));

  // 4. Valid manifest
  {
    std::ofstream out(tmp_dir / "station.toml");
    out << "[station]\nformat = 0\nname = \"my-service\"\nversion = \"1.2.3\"\nlanguage = \"cpp\"\nrun = \"build/my-bin\"\nport = 9000\n"
        << "toolkits = [\"opencv\"]\n[test]\ngolden = \"expected.json\"\n";
  }
  err.clear();
  auto m_valid = core::StationManager::load_manifest(tmp_dir, &err);
  CHECK(m_valid.has_manifest);
  CHECK(err.empty());
  CHECK(m_valid.format == 0);
  CHECK(m_valid.name == "my-service");
  CHECK(m_valid.version == "1.2.3");
  CHECK(m_valid.language == "cpp");
  CHECK(m_valid.run == "build/my-bin");
  CHECK(m_valid.port == 9000);
  CHECK(m_valid.descriptor == "descriptor.toml");
  CHECK(m_valid.toolkits == std::vector<std::string>{"opencv"});
  CHECK(m_valid.golden == "expected.json");

  fs::remove_all(tmp_dir, ec);
}

TEST_CASE("StationManifest load_manifest validates solver setting in station.toml") {
  const fs::path tmp_dir = fs::temp_directory_path() / "pb_test_manifest_solver";
  std::error_code ec;
  fs::remove_all(tmp_dir, ec);
  fs::create_directories(tmp_dir, ec);

  // 1. Valid solver in [station]
  {
    std::ofstream out(tmp_dir / "station.toml");
    out << "[station]\nformat = 0\nname = \"test-solver\"\nlanguage = \"python\"\nrun = \"server.py\"\nsolver = \"rk45\"\n";
  }
  std::string err;
  auto m_valid = core::StationManager::load_manifest(tmp_dir, &err);
  CHECK(m_valid.has_manifest);
  CHECK(err.empty());
  CHECK(m_valid.solver == "rk45");

  // 2. Valid solver in [run]
  {
    std::ofstream out(tmp_dir / "station.toml");
    out << "[station]\nformat = 0\nname = \"test-solver-run\"\nlanguage = \"python\"\nrun = \"server.py\"\n\n[run]\nsolver = \"discrete\"\n";
  }
  err.clear();
  auto m_run = core::StationManager::load_manifest(tmp_dir, &err);
  CHECK(m_run.has_manifest);
  CHECK(err.empty());
  CHECK(m_run.solver == "discrete");

  // 3. Invalid solver name fails
  {
    std::ofstream out(tmp_dir / "station.toml");
    out << "[station]\nformat = 0\nname = \"bad-solver\"\nlanguage = \"python\"\nrun = \"server.py\"\nsolver = \"nonexistent_solver\"\n";
  }
  err.clear();
  auto m_bad = core::StationManager::load_manifest(tmp_dir, &err);
  CHECK_FALSE(m_bad.has_manifest);
  CHECK_THAT(err, ContainsSubstring("invalid solver 'nonexistent_solver'"));

  fs::remove_all(tmp_dir, ec);
}

TEST_CASE("StationManager check_station checks solver setting and solver api detection") {
  const fs::path tmp_dir = fs::temp_directory_path() / "pb_test_check_solver";
  std::error_code ec;
  fs::remove_all(tmp_dir, ec);
  fs::create_directories(tmp_dir, ec);

  {
    std::ofstream btoml(tmp_dir / "station.toml");
    btoml
        << "[station]\nformat = 0\nname = \"solver-check\"\nlanguage = \"python\"\nrun = \"server.py\"\nsolver = \"rk45\"\n";
  }
  {
    std::ofstream srv(tmp_dir / "server.py");
    srv << "# dummy\n";
  }
  {
    std::ofstream desc(tmp_dir / "descriptor.toml");
    desc << "domain = \"solver-check\"\nimport = [\"math\"]\n";
  }

  auto res = core::StationManager::check_station(tmp_dir, /*fast=*/true);
  CHECK(res.ok);
  CHECK(res.manifest_ok);
  CHECK(res.catalog_ok);
  CHECK(res.solver == "rk45");
  REQUIRE(res.steps.size() >= 2);
  CHECK_THAT(res.steps[0].message, ContainsSubstring("solver rk45"));
  CHECK_THAT(res.steps[1].message, ContainsSubstring("solver rk45"));

  fs::remove_all(tmp_dir, ec);
}

TEST_CASE("StationManager check_station says when it has no Python to run the protocol tests with, not exit 127") {
  const fs::path tmp_dir = fs::temp_directory_path() / "pb_test_check_no_python";
  std::error_code ec;
  fs::remove_all(tmp_dir, ec);
  fs::create_directories(tmp_dir / "bin", ec);
  std::ofstream(tmp_dir / "station.toml")
      << "[station]\nformat = 0\nname = \"no-python\"\nlanguage = \"python\"\nrun = \"server.py\"\n";
  std::ofstream(tmp_dir / "server.py") << "# dummy\n";
  std::ofstream(tmp_dir / "descriptor.toml") << "domain = \"no-python\"\nimport = [\"math\"]\n";
  // a computer with no python3: an empty folder is its whole PATH, and nothing names another Python
  const char* path = std::getenv("PATH");
  const std::string was_path = path ? path : "";
  const char* named = std::getenv("PAPERBOAT_PYTHON");
  const std::string was_named = named ? named : "";
  ::setenv("PATH", (tmp_dir / "bin").c_str(), 1);
  ::unsetenv("PAPERBOAT_PYTHON");
  const auto res = core::StationManager::check_station(tmp_dir, /*fast=*/false);
  ::setenv("PATH", was_path.c_str(), 1);
  if (named) ::setenv("PAPERBOAT_PYTHON", was_named.c_str(), 1);

  CHECK_FALSE(res.ok);
  REQUIRE_FALSE(res.errors.empty());
  CHECK_THAT(res.errors.back(), ContainsSubstring("no python3 was found"));
  CHECK_THAT(res.errors.back(), ContainsSubstring("no environment of its own"));
  CHECK_THAT(res.errors.back(), ContainsSubstring("PAPERBOAT_PYTHON"));
  CHECK_THAT(res.errors.back(), !ContainsSubstring("127"));
  REQUIRE_FALSE(res.steps.empty());
  CHECK(res.steps.back().name == "smoke");
  CHECK_FALSE(res.steps.back().ok);
  fs::remove_all(tmp_dir, ec);
}

// simplicial#599: the station is the check's own child, so once it exits it is a zombie, which counted as running: the
// check waited minutes for its port. Its log was added to, so the reason came after those of every earlier check.
TEST_CASE("simplicial check says at once why a station exited, in its own words only") {
  const fs::path tmp_dir = fs::temp_directory_path() / "pb_test_check_exited";
  const fs::path dir = tmp_dir / "station", run = tmp_dir / "run";
  std::error_code ec;
  fs::remove_all(tmp_dir, ec);
  fs::create_directories(dir, ec);
  fs::create_directories(run, ec);
  std::ofstream(dir / "station.toml")
      << "[station]\nformat = 0\nname = \"exits\"\nlanguage = \"python\"\nrun = \"station.py\"\n";
  std::ofstream(dir / "station.py") << "# never run: there is no paperboatd to give it a Python\n";
  // the whole PATH: a Python, which is only looked for (nothing answers it could test), and no paperboatd
  fs::create_directories(tmp_dir / "bin", ec);
  std::ofstream(tmp_dir / "bin" / "python3") << "#!/bin/sh\nexit 0\n";
  fs::permissions(tmp_dir / "bin" / "python3", fs::perms::owner_all, ec);
  std::ofstream(dir / "descriptor.toml") << "domain = \"exits\"\nimport = [\"math\"]\n";
  for (int port = 18765; port <= 18999; ++port)  // the check takes one of these
    std::ofstream(run / ("smoke-" + std::to_string(port) + ".log")) << "an earlier check's station\n";

  const auto res = core::ProcessRunner::run_sync({PAPERBOAT_TEST_CLI, "check", dir.string()}, tmp_dir,
                                                 {{"PAPERBOAT_RUNTIME_DIR", run.string()},
                                                  {"PAPERBOAT_HOME", (tmp_dir / "home").string()},
                                                  {"PATH", (tmp_dir / "bin").string()},
                                                  {"PAPERBOAT_PYTHON", ""},
                                                  {"PAPERBOATD", ""}},
                                                 std::chrono::seconds(30));
  const std::string said = res.stdout_text + res.stderr_text;
  INFO(said);
  CHECK_FALSE(res.timed_out);
  CHECK_FALSE(res.ok());
  CHECK_THAT(said, ContainsSubstring("station failed to start on port"));
  CHECK_THAT(said, ContainsSubstring("error: paperboatd not found"));
  CHECK_THAT(said, !ContainsSubstring("an earlier check's station"));
  fs::remove_all(tmp_dir, ec);
}

TEST_CASE("a Mac's python3 that is Apple's stub is not run, and is missing when xcode-select -p fails") {
  const fs::path tmp_dir = fs::temp_directory_path() / "pb_test_apple_python_stub";
  std::error_code ec;
  fs::remove_all(tmp_dir, ec);
  fs::create_directories(tmp_dir / "stub", ec);
  fs::create_directories(tmp_dir / "real", ec);
  fs::create_directories(tmp_dir / "tools", ec);
  const auto program = [&](const fs::path& at, const std::string& body) {
    std::ofstream(at) << "#!/bin/sh\n" << body << "\n";
    fs::permissions(at, fs::perms::owner_all, ec);
  };
  // the stub opens a window on a Mac: here it leaves a mark if it is ever run
  program(tmp_dir / "stub" / "python3", "echo ran > '" + (tmp_dir / "stub-ran").string() + "'");
  program(tmp_dir / "real" / "python3", "exit 0");
  program(tmp_dir / "tools" / "tools-missing", "echo asked >> '" + (tmp_dir / "asked").string() + "'\nexit 2");
  program(tmp_dir / "tools" / "tools-there",
          "echo asked >> '" + (tmp_dir / "asked").string() + "'\necho /Library/Developer");
  const auto search = [&](const std::string& path, bool stub, const std::string& tools) {
    core::StationManager::PythonSearch where;
    where.path = path;
    if (stub) where.apple_stub = tmp_dir / "stub" / "python3";
    where.xcode_select = (tmp_dir / "tools" / tools).string();
    return where;
  };
  const std::string stub_dir = (tmp_dir / "stub").string(), real_dir = (tmp_dir / "real").string();
  const auto asked = [&] { return fs::exists(tmp_dir / "asked"); };

  // no tools: missing, the message names the way to get them, and the stub was never run
  const std::string why = core::StationManager::python_missing("python3", search(stub_dir, true, "tools-missing"));
  CHECK_THAT(why, ContainsSubstring("no python3 was found"));
  CHECK_THAT(why, ContainsSubstring("xcode-select --install"));
  CHECK_THAT(why, ContainsSubstring("PAPERBOAT_PYTHON"));
  CHECK(asked());
  // the same, when it is named, not found on the PATH
  const std::string named =
      core::StationManager::python_missing(tmp_dir / "stub" / "python3", search(stub_dir, true, "tools-missing"));
  CHECK_THAT(named, ContainsSubstring("xcode-select --install"));
  // the stub is first on the PATH, so it is the one that would run, whatever follows it
  CHECK_THAT(core::StationManager::python_missing("python3", search(stub_dir + ":" + real_dir, true, "tools-missing")),
             ContainsSubstring("xcode-select --install"));

  // the tools are there: it is a Python
  fs::remove(tmp_dir / "asked", ec);
  CHECK(core::StationManager::python_missing("python3", search(stub_dir, true, "tools-there")).empty());
  CHECK(asked());

  // not the stub, or not a Mac (no stub named): xcode-select is not asked
  fs::remove(tmp_dir / "asked", ec);
  CHECK(core::StationManager::python_missing("python3", search(real_dir + ":" + stub_dir, true, "tools-missing"))
            .empty());
  CHECK(core::StationManager::python_missing("python3", search(stub_dir, false, "tools-missing")).empty());
  CHECK_FALSE(asked());
  CHECK_FALSE(fs::exists(tmp_dir / "stub-ran"));
  fs::remove_all(tmp_dir, ec);
}

TEST_CASE("StationManager check_station handles broken descriptor with line accuracy") {
  const fs::path tmp_dir = fs::temp_directory_path() / "pb_test_broken_desc";
  std::error_code ec;
  fs::remove_all(tmp_dir, ec);
  fs::create_directories(tmp_dir, ec);

  {
    std::ofstream btoml(tmp_dir / "station.toml");
    btoml << "[station]\nformat = 0\nname = \"broken\"\nlanguage = \"python\"\nrun = \"server.py\"\n";
  }
  {
    std::ofstream srv(tmp_dir / "server.py");
    srv << "# dummy\n";
  }
  {
    std::ofstream desc(tmp_dir / "descriptor.toml");
    desc << "domain = \"broken\"\nthis is invalid syntax !!!\n";
  }

  auto res = core::StationManager::check_station(tmp_dir, /*fast=*/true);
  CHECK_FALSE(res.ok);
  CHECK_FALSE(res.manifest_ok);
  REQUIRE_FALSE(res.errors.empty());
  CHECK_THAT(res.errors.front(), ContainsSubstring("descriptor syntax error"));
  CHECK_THAT(res.errors.front(), ContainsSubstring(":2:"));

  fs::remove_all(tmp_dir, ec);
}

TEST_CASE("StationManager check_station detects missing block in descriptor") {
  const fs::path tmp_dir = fs::temp_directory_path() / "pb_test_missing_block";
  std::error_code ec;
  fs::remove_all(tmp_dir, ec);
  fs::create_directories(tmp_dir, ec);

  {
    std::ofstream btoml(tmp_dir / "station.toml");
    btoml << "[station]\nformat = 0\nname = \"missing-block\"\nlanguage = \"python\"\nrun = \"server.py\"\n";
  }
  {
    std::ofstream srv(tmp_dir / "server.py");
    srv << "# dummy\n";
  }
  {
    std::ofstream desc(tmp_dir / "descriptor.toml");
    desc << "domain = \"missing-block\"\nimport = [\"math\"]\n[[blocks]]\nuse = \"math/totally_nonexistent_xyz\"\n";
  }

  auto res = core::StationManager::check_station(tmp_dir, /*fast=*/true);
  CHECK_FALSE(res.ok);
  CHECK(res.manifest_ok);
  CHECK_FALSE(res.catalog_ok);
  REQUIRE_FALSE(res.errors.empty());
  CHECK_THAT(res.errors.front(), ContainsSubstring("no template \"math/totally_nonexistent_xyz\""));

  fs::remove_all(tmp_dir, ec);
}

TEST_CASE("StationManager check_station handles toolkit = ['__all__'] importing all built-in blocks") {
  const fs::path tmp_dir = fs::temp_directory_path() / "pb_test_all_toolkits";
  std::error_code ec;
  fs::remove_all(tmp_dir, ec);
  fs::create_directories(tmp_dir, ec);

  {
    std::ofstream btoml(tmp_dir / "station.toml");
    btoml
        << "[station]\nformat = 0\nname = \"all-toolkits\"\nlanguage = \"python\"\nrun = \"server.py\"\ntoolkit = [\"__all__\"]\n";
  }
  {
    std::ofstream srv(tmp_dir / "server.py");
    srv << "# dummy\n";
  }
  {
    std::ofstream desc(tmp_dir / "descriptor.toml");
    desc << "domain = \"all-toolkits\"\ntoolkit = [\"__all__\"]\n";
  }

  auto res = core::StationManager::check_station(tmp_dir, /*fast=*/true);
  CHECK(res.ok);
  CHECK(res.manifest_ok);
  CHECK(res.catalog_ok);
  CHECK(res.block_count > 20);  // Imports all built-in packages

  fs::remove_all(tmp_dir, ec);
}

TEST_CASE("StationManager pack_station and unpack_station roundtrip excludes build junk") {
  const fs::path src_dir = fs::temp_directory_path() / "test_roundtrip_station";
  const fs::path pkg_path = fs::temp_directory_path() / "test_roundtrip.pst";
  const fs::path unpack_dir = fs::temp_directory_path() / "test_roundtrip_unpacked";

  std::error_code ec;
  fs::remove_all(src_dir, ec);
  fs::remove(pkg_path, ec);
  fs::remove_all(unpack_dir, ec);
  fs::create_directories(src_dir / "build");
  std::ofstream(src_dir / "station.toml")
      << "[station]\nformat = 0\nname = \"cart-pole\"\nversion = \"0.1.0\"\n"
         "language = \"python\"\nrun = \"server.py\"\ndescriptor = \"descriptor.toml\"\n";
  std::ofstream(src_dir / "descriptor.toml") << "domain = \"cart-pole\"\nimport = [\"math\"]\n";
  std::ofstream(src_dir / "server.py") << "\n";
  std::ofstream(src_dir / "build" / "junk.o") << "junk\n";

  // Pack station
  auto pack_res = core::StationManager::pack_station(src_dir, pkg_path, /*fast=*/true);
  REQUIRE(pack_res.ok);
  CHECK(fs::is_regular_file(pkg_path));

  // Unpack over an older unpack (#171): its stale file goes, the package's files replace it
  fs::create_directories(unpack_dir);
  std::ofstream(unpack_dir / "stale.txt") << "from an older version\n";
  const fs::path killed = unpack_dir.parent_path() / ("." + unpack_dir.filename().string() + ".unpack-killed");
  fs::create_directories(killed);  // an unpack killed before it finished: cleaned by the next one
  auto unpack_res = core::StationManager::unpack_station(pkg_path, unpack_dir, /*verify=*/true);
  REQUIRE(unpack_res.ok);
  CHECK_FALSE(fs::exists(unpack_dir / "stale.txt"));
  for (const auto& e : fs::directory_iterator(unpack_dir.parent_path()))  // no stage or old folder left beside it
    CHECK_FALSE(e.path().filename().string().starts_with("." + unpack_dir.filename().string()));

  // Over the size cap: refused before a byte is written (a zip bomb)
  const auto capped =
      core::ProcessRunner::run_sync({"python3", "-c",
                                     "import package_station as p, pathlib, sys; p.MAX_UNPACK_BYTES = 3; "
                                     "print(p.cmd_unpack(pathlib.Path(sys.argv[1]), pathlib.Path(sys.argv[2]), True))",
                                     pkg_path.string(), (unpack_dir.string() + "_capped")},
                                    {}, {{"PYTHONPATH", (tk::find_repo_root() / "scripts").string()}});
  CHECK_THAT(capped.stdout_text, ContainsSubstring("over the 3 limit"));
  CHECK_FALSE(fs::exists(unpack_dir.string() + "_capped"));
  CHECK(unpack_res.file_count == pack_res.file_count);
  CHECK(fs::is_regular_file(unpack_dir / "station.toml"));
  CHECK(fs::is_regular_file(unpack_dir / "descriptor.toml"));
  CHECK_FALSE(fs::exists(unpack_dir / "build"));

  // Check the unpacked directory passes verification
  auto check_unpacked = core::StationManager::check_station(unpack_dir, /*fast=*/true);
  CHECK(check_unpacked.ok);
  CHECK(check_unpacked.name == "cart-pole");

  // `start x.pst` again: the same .pst isn't unpacked again, so the station's build/ stays and nothing rebuilds
  fs::create_directories(unpack_dir / "build");
  std::ofstream(unpack_dir / "build" / "station.o") << "built\n";
  const auto again = core::StationManager::unpack_station(pkg_path, unpack_dir, /*verify=*/true);
  REQUIRE(again.ok);
  CHECK(fs::is_regular_file(unpack_dir / "build" / "station.o"));

  // the same version repacked with a change: the new files, and build/ kept for an incremental build. The sources
  // were unpacked before the last build (older than its object): an unchanged one keeps its time, so it isn't
  // rebuilt; the changed one is newer than the object, so it is
  const auto long_ago = fs::last_write_time(unpack_dir / "build" / "station.o") - std::chrono::hours(1);
  fs::last_write_time(unpack_dir / "server.py", long_ago);
  fs::last_write_time(unpack_dir / "descriptor.toml", long_ago);
  std::ofstream(src_dir / "server.py") << "# changed\n";
  REQUIRE(core::StationManager::pack_station(src_dir, pkg_path, /*fast=*/true).ok);
  const auto repacked = core::StationManager::unpack_station(pkg_path, unpack_dir, /*verify=*/true);
  REQUIRE(repacked.ok);
  CHECK(fs::is_regular_file(unpack_dir / "build" / "station.o"));
  std::ifstream changed(unpack_dir / "server.py");
  CHECK(std::string(std::istreambuf_iterator<char>(changed), {}) == "# changed\n");
  // a bool for Catch2: libc++'s file_time_type counts in __int128, which it can't print (#368)
  CHECK((fs::last_write_time(unpack_dir / "server.py") > fs::last_write_time(unpack_dir / "build" / "station.o")));
  CHECK((fs::last_write_time(unpack_dir / "descriptor.toml") == long_ago));

  // Clean up
  fs::remove_all(src_dir, ec);
  fs::remove(pkg_path, ec);
  fs::remove_all(unpack_dir, ec);
  fs::remove_all(unpack_dir.string() + "_capped", ec);
}

// A station's files are the user's: a .pst packed or unpacked over one keeps its mode, and never replaces a read-only
// one (#608)
TEST_CASE("pack and unpack keep a file's mode and refuse a read-only one (#608)") {
  const fs::path root = fs::temp_directory_path() / ("pb_pack_modes_" + std::to_string(::getpid()));
  const fs::path src = root / "src", pkg = root / "a.pst", out = root / "out";
  fs::remove_all(root);
  fs::create_directories(src);
  std::ofstream(src / "station.toml")
      << "[station]\nformat = 0\nname = \"cart-pole\"\nversion = \"0.1.0\"\n"
         "language = \"python\"\nrun = \"server.py\"\ndescriptor = \"descriptor.toml\"\n";
  std::ofstream(src / "descriptor.toml") << "domain = \"cart-pole\"\nimport = [\"math\"]\n";
  std::ofstream(src / "server.py") << "# one\n";
  const auto pack = [&] { return core::StationManager::pack_station(src, pkg, /*fast=*/true); };
  const auto unpack = [&] { return core::StationManager::unpack_station(pkg, out, /*verify=*/true); };
  const auto text = [](const fs::path& file) {
    std::ifstream in(file, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), {});
  };
  const auto mode = [](const fs::path& file) { return fs::status(file).permissions(); };
  const fs::perms mine = fs::perms::owner_read | fs::perms::owner_write;
  const fs::perms program = mine | fs::perms::owner_exec;
  const fs::perms locked = fs::perms::owner_read;

  REQUIRE(pack().ok);
  REQUIRE(unpack().ok);
  fs::permissions(out / "server.py", program);
  fs::permissions(out / "descriptor.toml", mine);
  std::ofstream(src / "server.py") << "# two\n";
  fs::permissions(pkg, mine);
  REQUIRE(pack().ok);
  CHECK((mode(pkg) == mine));
  REQUIRE(unpack().ok);
  CHECK(text(out / "server.py") == "# two\n");
  CHECK((mode(out / "server.py") == program));
  CHECK((mode(out / "descriptor.toml") == mine));

  // a read-only file the package would change: nothing is unpacked
  fs::permissions(out / "server.py", locked);
  std::ofstream(src / "server.py") << "# three\n";
  REQUIRE(pack().ok);
  const auto refused = unpack();
  CHECK_FALSE(refused.ok);
  REQUIRE(refused.errors.size() == 1);
  CHECK(refused.errors.front() == "server.py is read-only: pick another name, or make it writable first");
  CHECK(text(out / "server.py") == "# two\n");
  CHECK((mode(out / "server.py") == locked));
  for (const auto& e : fs::directory_iterator(root))  // no stage or old folder left beside it
    CHECK_FALSE(e.path().filename().string().starts_with(".out."));

  // one it leaves as it is may stay read-only
  fs::permissions(out / "server.py", mine);
  fs::permissions(out / "descriptor.toml", locked);
  REQUIRE(unpack().ok);
  CHECK(text(out / "server.py") == "# three\n");
  CHECK((mode(out / "descriptor.toml") == locked));

  // a read-only .pst isn't packed over
  const std::string before = text(pkg);
  fs::permissions(pkg, locked);
  std::ofstream(src / "server.py") << "# four\n";
  const auto kept = pack();
  CHECK_FALSE(kept.ok);
  REQUIRE(kept.errors.size() == 1);
  CHECK(kept.errors.front() == "a.pst is read-only: pick another name, or make it writable first");
  CHECK(text(pkg) == before);
  fs::remove_all(root);
}

namespace {
// Runs package_station.py's Python with `code` (sys.argv[1:] = args): its stdout.
std::string packer_python(const std::string& code, const std::vector<std::string>& args) {
  std::vector<std::string> cmd = {"python3", "-c", "import json, sys, zipfile, pathlib, package_station as p\n" + code};
  cmd.insert(cmd.end(), args.begin(), args.end());
  return core::ProcessRunner::run_sync(cmd, {}, {{"PYTHONPATH", (tk::find_repo_root() / "scripts").string()}})
      .stdout_text;
}
}  // namespace

namespace {
// A stand-in for `paperboat` (PAPERBOAT_BIN), as the real CLI is: `module build <dir>` says what it does on stderr
// (pulling the image the first time, then building), writes build-wasm/station.wasm and its station.wasm.json as the
// build image does and prints the module's path; with --json, the result is JSON on stdout and nothing goes to stderr.
// A failure is "paperboat: <why>" on stderr, or {"error": <why>} on stdout with --json. Each call is logged; with `mode`
// "no-podman" it refuses as paperboat does with neither podman nor docker. `module toolkits` (paperboat#392) says the
// station links none, and isn't logged; nor is `toolkit list --json` (no optional toolkit here), nor `about --json`, which gives the CLI as 0.5.0 and its daemon as `daemon`
// (none running when empty). `digest`: the build image's digest, as a Paperboat that says it does (`module toolkits`'
// build_digest, and station.wasm.json's from `module build`; QA B2); none when empty, as Paperboat 0.5.0.
fs::path fake_paperboat(const fs::path& dir, const std::string& mode, int abi = 2, const std::string& daemon = "",
                        const std::string& digest = "") {
  fs::create_directories(dir);
  const fs::path bin = dir / "paperboat";
  std::ofstream(bin)
      << "#!/usr/bin/env python3\n"
         "import hashlib, json, pathlib, sys\n"
         "sys.path.insert(0, "
      << nlohmann::json((tk::find_repo_root() / "scripts").string()).dump()
      << ")\n"
         "import package_station as p\n"
         "digest = "
      << nlohmann::json(digest).dump()
      << "\n"
         "if sys.argv[1:3] == ['toolkit', 'list']:  # the optional toolkits: none\n"
         "    print('[{\"name\": \"base\", \"kind\": \"base\", \"commits\": {}}]'); sys.exit(0)\n"
         "if sys.argv[1:3] == ['module', 'toolkits']:  # what a module links (paperboat#392): no toolkit here\n"
         "    print(json.dumps({'toolkits': [], **({'build_digest': digest} if digest else {})})); sys.exit(0)\n"
         "if sys.argv[1:3] == ['example', 'list']:  # where examples are: none here\n"
         "    print('[]'); sys.exit(0)\n"
         "if sys.argv[1:3] == ['about', '--json']:\n"
         "    print(json.dumps({'paperboat': '0.5.0', 'daemon': "
      << (daemon.empty() ? std::string("None") : "{'version': '" + daemon + "'}")
      << "})); sys.exit(0)\n"
         "open("
      << nlohmann::json((dir / "calls.txt").string()).dump()
      << ", 'a').write(' '.join(sys.argv[1:]) + '\\n')\n"
         "as_json = '--json' in sys.argv\n"
         "def fail(why):\n"
         "    print(json.dumps({'error': why})) if as_json else sys.stderr.write('paperboat: ' + why + '\\n')\n"
         "    sys.exit(1)\n"
         "if "
      << (mode == "no-podman" ? "True" : "False")
      << ":\n"
         "    fail(\"a station's module is built in Paperboat's build image, which needs podman or docker, \"\n"
         "         \"and neither is here: install podman (podman.io), then try again\")\n"
         "d = pathlib.Path(sys.argv[3]); out = pathlib.Path(sys.argv[sys.argv.index('--to') + 1]) if '--to' in sys.argv else d / 'build-wasm'\n"
         "out.mkdir(parents=True, exist_ok=True)\n"
         "if not as_json:\n"
         "    sys.stderr.write('pulling paperboat-runtime-wasm-build…\\n'); sys.stderr.flush()\n"
         "    sys.stderr.write(f\"building {d.name}'s module in the build image…\\n\")\n"
         "m = b'\\0asm\\1\\0\\0\\0' + p.module_sources(d).encode()\n"
         "(out / 'station.wasm').write_bytes(m)\n"
         "(out / 'station.wasm.json').write_text(json.dumps({'abi': "
      << abi
      << ", 'build_image': 'paperboat-runtime-wasm-build:0.2.0-r1', "
         "'sources': p.module_sources(d), 'sha256': hashlib.sha256(m).hexdigest(), **({'build_digest': digest} if digest else {})}))\n"
         "print(json.dumps({'module': str(out / 'station.wasm')}) if as_json else str(out / 'station.wasm'))\n";
  fs::permissions(bin, fs::perms::owner_all);
  return bin;
}

using stand_in::UsePaperboat;

// package_station.py's cmd_pack of `src` into `pkg`, with PAPERBOAT_BIN = `bin`: its result
// (and what it said on stderr, to `said`)
nlohmann::json pack_with(const fs::path& bin, const fs::path& src, const fs::path& pkg, const std::string& before = "",
                         std::string* said = nullptr) {
  const auto r = core::ProcessRunner::run_sync(
      {"python3", "-c",
       "import json, sys, pathlib, package_station as p\n" + before +
           "print(json.dumps(p.cmd_pack(pathlib.Path(sys.argv[1]), pathlib.Path(sys.argv[2]))))",
       src.string(), pkg.string()},
      {}, {{"PYTHONPATH", (tk::find_repo_root() / "scripts").string()}, {"PAPERBOAT_BIN", bin.string()}});
  INFO(r.stderr_text);
  if (said) *said = r.stderr_text;
  return nlohmann::json::parse(r.stdout_text);
}

std::vector<std::string> lines_of(const fs::path& f) {
  std::ifstream in(f);
  std::vector<std::string> out;
  for (std::string l; std::getline(in, l);) out.push_back(l);
  return out;
}
}  // namespace

// QA of Simplicial's next minor, B2: modules built in the r2 build image were taken as current after an upgrade to a
// Paperboat with r3 (same sources, bytes and ABI), so they were never built again and r3's toolkit web parts never placed.
// The build image's digest is part of what makes a module current: one built in another image, or in one that didn't
// say (built before), is built again, a .pst's too. A Paperboat that names no digest (0.5.0) decides as before.
TEST_CASE("a module built in another build image is built again, a .pst's too (QA B2)") {
  const fs::path root = fs::temp_directory_path() / ("pb_module_image_" + std::to_string(::getpid()));
  std::error_code ec;
  fs::remove_all(root, ec);
  const fs::path src = root / "dc-motor", pkg = root / "dc-motor.pst";
  fs::create_directories(src / "domain");
  std::ofstream(src / "station.toml")
      << "[station]\nformat = 0\nname = \"dc-motor\"\nversion = \"0.1.0\"\n"
         "language = \"cpp\"\nrun = \"build/dc-motor\"\ndescriptor = \"descriptor.toml\"\n";
  std::ofstream(src / "descriptor.toml") << "domain = \"motor\"\n";
  std::ofstream(src / "main.cpp") << "int main() {}\n";
  std::ofstream(src / "domain" / "motor.cpp") << "// motor\n";
  const std::string r2 = "sha256:" + std::string(64, '2'), r3 = "sha256:" + std::string(64, '3');
  const fs::path old = fake_paperboat(root / "r2", "build", 2, "", r2),
                 now = fake_paperboat(root / "r3", "build", 2, "", r3), before = fake_paperboat(root / "050", "build"),
                 refuses = fake_paperboat(root / "r3-no-podman", "no-podman", 2, "", r3);
  const auto calls = [&](const char* who) { return lines_of(root / who / "calls.txt").size(); };
  const auto packed_module = [&] {
    return nlohmann::json::parse(packer_python(
        "z = zipfile.ZipFile(sys.argv[1]); print(json.dumps(json.loads(z.read('PACKAGE.json')).get('module')))",
        {pkg.string()}));
  };
  // package_station.py module (the start's) of `dir`, with PAPERBOAT_BIN = `bin`
  const auto start_module = [&](const fs::path& bin, const fs::path& dir) {
    const auto r = core::ProcessRunner::run_sync(
        {"python3", "-c",
         "import json, sys, pathlib, package_station as p\nprint(json.dumps(p.cmd_module(pathlib.Path(sys.argv[1]), True)))",
         dir.string()},
        {}, {{"PYTHONPATH", (tk::find_repo_root() / "scripts").string()}, {"PAPERBOAT_BIN", bin.string()}});
    INFO(r.stderr_text);
    return nlohmann::json::parse(r.stdout_text);
  };

  // built in r2, and current there
  REQUIRE(pack_with(old, src, pkg)["ok"] == true);
  REQUIRE(pack_with(old, src, pkg)["ok"] == true);
  CHECK(calls("r2") == 1);
  CHECK(packed_module()["build_digest"] == r2);  // the .pst says which image built its module
  // Paperboat 0.5.0 names no image: as before, the module is current
  REQUIRE(pack_with(before, src, pkg)["ok"] == true);
  CHECK(calls("050") == 0);
  // an upgrade to r3: the same sources, bytes and ABI, but another image: built again
  auto r = pack_with(now, src, pkg);
  INFO(r.dump());
  REQUIRE(r["ok"] == true);
  CHECK(calls("r3") == 1);
  CHECK(packed_module()["build_digest"] == r3);
  REQUIRE(pack_with(now, src, pkg)["ok"] == true);
  CHECK(calls("r3") == 1);  // and current from then on
  // a module that says no image (built before Paperboat said it): built again too
  fs::remove_all(src / "build-wasm", ec);
  REQUIRE(pack_with(before, src, pkg)["ok"] == true);
  CHECK(start_module(now, src)["built"] == true);
  CHECK(calls("r3") == 2);

  // a .pst carrying an r2 module, unpacked and started on r3: built again, so r3 places its toolkits' web parts
  fs::remove_all(src / "build-wasm", ec);
  REQUIRE(pack_with(old, src, pkg)["ok"] == true);
  const fs::path unpacked = root / "unpacked";
  REQUIRE(nlohmann::json::parse(packer_python(
              "print(json.dumps(p.cmd_unpack(pathlib.Path(sys.argv[1]), pathlib.Path(sys.argv[2]), True)))",
              {pkg.string(), unpacked.string()}))["ok"] == true);
  // nothing to build it with: the module it carries still runs, as it did before the upgrade
  const auto kept = start_module(refuses, unpacked);
  INFO(kept.dump());
  CHECK(kept["ok"] == true);
  CHECK(kept["built"] == false);
  CHECK(calls("r3-no-podman") == 1);
  const auto built = start_module(now, unpacked);
  INFO(built.dump());
  CHECK(built["ok"] == true);
  CHECK(built["built"] == true);
  CHECK(calls("r3") == 3);
  CHECK(start_module(now, unpacked)["built"] == false);  // current now
  fs::remove_all(root, ec);
}

TEST_CASE("pack builds a C++ station's missing or stale module through paperboat module build (paperboat#300)") {
  const fs::path root = fs::temp_directory_path() / "pb_pack_builds_module";
  std::error_code ec;
  fs::remove_all(root, ec);
  const fs::path src = root / "dc-motor", pkg = root / "dc-motor.pst", tools = root / "bin";
  fs::create_directories(src / "domain");
  std::ofstream(src / "station.toml")
      << "[station]\nformat = 0\nname = \"dc-motor\"\nversion = \"0.1.0\"\n"
         "language = \"cpp\"\nrun = \"build/dc-motor\"\ndescriptor = \"descriptor.toml\"\n";
  std::ofstream(src / "descriptor.toml") << "domain = \"motor\"\n";
  std::ofstream(src / "main.cpp") << "int main() {}\n";
  std::ofstream(src / "domain" / "motor.cpp") << "// motor\n";
  const fs::path bin = fake_paperboat(tools, "build");
  const auto calls = [&] { return lines_of(tools / "calls.txt"); };
  const auto packed_module = [&] {
    return nlohmann::json::parse(packer_python(
        "z = zipfile.ZipFile(sys.argv[1]); print(json.dumps(json.loads(z.read('PACKAGE.json')).get('module')))",
        {pkg.string()}));
  };

  // the ABI pack rebuilds below: never newer than the engine's own
  std::ifstream h(tk::find_repo_root() / "engine" / "core" / "include" / "paperboat" / "system.h");
  const std::string header{std::istreambuf_iterator<char>(h), {}};
  const auto at = header.find("#define PB_SYSTEM_ABI ");
  REQUIRE(at != std::string::npos);
  const int engine_abi = std::stoi(header.substr(at + 22, header.find('\n', at) - at - 22));
  const int pack_abi = std::stoi(packer_python("print(p.SYSTEM_ABI)", {}));
  CHECK(pack_abi >= 2);
  CHECK(pack_abi <= engine_abi);

  // no module: built, then packed; what the build says (pulling the image the first time) reaches the user as it comes
  std::string said;
  auto r = pack_with(bin, src, pkg, "", &said);
  INFO(r.dump());
  REQUIRE(r["ok"] == true);
  CHECK(calls() == std::vector<std::string>{"module build " + src.string()});
  CHECK_THAT(said, ContainsSubstring(
                       "pulling paperboat-runtime-wasm-build…\nbuilding dc-motor's module in the build image…\n"));
  CHECK(packed_module()["build_image"] == "paperboat-runtime-wasm-build:0.2.0-r1");

  // up to date: not built again
  REQUIRE(pack_with(bin, src, pkg)["ok"] == true);
  CHECK(calls().size() == 1);

  // stale (domain/ changed since): built again, and the new one packed
  std::ofstream(src / "domain" / "motor.cpp") << "// motor, changed\n";
  REQUIRE(pack_with(bin, src, pkg)["ok"] == true);
  CHECK(calls().size() == 2);
  CHECK(packed_module()["sources"] ==
        packer_python("print(p.module_sources(pathlib.Path(sys.argv[1])))", {src.string()}).substr(0, 64));

  // its bytes changed since its build: built again
  std::ofstream(src / "build-wasm" / "station.wasm", std::ios::binary) << "patched";
  REQUIRE(pack_with(bin, src, pkg)["ok"] == true);
  CHECK(calls().size() == 3);

  // built for an older ABI than this engine's: built again (here the engine's is pretended newer)
  REQUIRE(pack_with(bin, src, pkg, "p.SYSTEM_ABI = 3\n")["ok"] ==
          false);  // the stand-in still builds ABI 2: never packed
  CHECK(calls().size() == 4);

  // a stale module at the station's root (from an unpacked .pst, say) doesn't hide the one the build just wrote
  fs::remove_all(src / "build-wasm");
  std::ofstream(src / "station.wasm", std::ios::binary) << "\0asm old";
  std::ofstream(src / "station.wasm.json") << R"({"abi": 1, "build_image": "old", "sources": "old", "sha256": "old"})";
  r = pack_with(bin, src, pkg);
  INFO(r.dump());
  REQUIRE(r["ok"] == true);
  CHECK(calls().size() == 5);
  CHECK(packed_module()["build_image"] == "paperboat-runtime-wasm-build:0.2.0-r1");
  CHECK(packed_module()["sources"] ==
        packer_python("print(p.module_sources(pathlib.Path(sys.argv[1])))", {src.string()}).substr(0, 64));
  fs::remove(src / "station.wasm");
  fs::remove(src / "station.wasm.json");

  // a module that still isn't right after its build is never packed
  const fs::path wrong = fake_paperboat(root / "wrong", "build", 0);
  fs::remove_all(src / "build-wasm");
  const auto bad = pack_with(wrong, src, pkg);
  CHECK(bad["ok"] == false);
  CHECK_THAT(bad["error"].get<std::string>(), ContainsSubstring("abi"));

  // a Paperboat whose build image builds ABI 1 (0.4.0's): building again can't help, so pack says a newer Paperboat is
  // needed, not to rebuild
  const fs::path released = fake_paperboat(root / "released", "build", 1);
  fs::remove_all(src / "build-wasm");
  const auto old = pack_with(released, src, pkg);
  CHECK(old["ok"] == false);
  const std::string too_old = old["error"].get<std::string>();
  CHECK_THAT(too_old, ContainsSubstring("for ABI 1, older than this engine's 2"));
  CHECK_THAT(too_old, ContainsSubstring("this Paperboat is too old"));
  CHECK_THAT(too_old, ContainsSubstring("Install a newer Paperboat"));
  CHECK_THAT(too_old, ContainsSubstring("0.6.0 or newer"));
  CHECK_THAT(too_old, !ContainsSubstring("rebuild it"));
  CHECK(lines_of(root / "released" / "calls.txt").size() == 1);  // built once

  // the same with Paperboat 0.5.0 installed and an older paperboatd still running (left by an upgrade, paperboat's QA
  // 0.5.0, B1): it built the module with its own image, so the fix is to stop it, not a newer Paperboat
  const fs::path stale = fake_paperboat(root / "stale", "build", 1, "0.4.0");
  fs::remove_all(src / "build-wasm");
  const auto stale_daemon = pack_with(stale, src, pkg);
  CHECK(stale_daemon["ok"] == false);
  const std::string restart = stale_daemon["error"].get<std::string>();
  CHECK_THAT(restart, ContainsSubstring("paperboatd 0.4.0 still runs, not the Paperboat 0.5.0 installed"));
  CHECK_THAT(restart, ContainsSubstring("paperboat daemon stop"));
  CHECK_THAT(restart, !ContainsSubstring("Install a newer Paperboat"));
  CHECK(lines_of(root / "stale" / "calls.txt").size() == 1);

  // a Python station with a main.cpp isn't built: as before
  fs::remove(pkg, ec);
  fs::remove_all(src / "build-wasm");
  std::ofstream(src / "station.toml")
      << "[station]\nformat = 0\nname = \"dc-motor\"\nversion = \"0.1.0\"\n"
         "language = \"python\"\nrun = \"server.py\"\ndescriptor = \"descriptor.toml\"\n";
  REQUIRE(pack_with(bin, src, pkg)["ok"] == true);
  CHECK(calls().size() == 5);
  fs::remove_all(root, ec);
}

TEST_CASE(
    "pack refuses a C++ station whose module can't be built: no podman or docker, or no paperboat (paperboat#300)") {
  const fs::path root = fs::temp_directory_path() / "pb_pack_no_podman";
  std::error_code ec;
  fs::remove_all(root, ec);
  const fs::path src = root / "dc-motor", pkg = root / "dc-motor.pst";
  fs::create_directories(src);
  std::ofstream(src / "station.toml")
      << "[station]\nformat = 0\nname = \"dc-motor\"\nversion = \"0.1.0\"\n"
         "language = \"cpp\"\nrun = \"build/dc-motor\"\ndescriptor = \"descriptor.toml\"\n";
  std::ofstream(src / "descriptor.toml") << "domain = \"motor\"\n";
  std::ofstream(src / "main.cpp") << "int main() {}\n";

  const auto r = pack_with(fake_paperboat(root / "bin", "no-podman"), src, pkg);
  CHECK(r["ok"] == false);
  const std::string why = r["error"];
  CHECK_THAT(why, ContainsSubstring("needs podman or docker"));  // the cause
  CHECK_THAT(why, ContainsSubstring("install podman"));  // and the fix
  CHECK_THAT(why,
             !ContainsSubstring("{") && !ContainsSubstring("paperboat: "));  // as words, not the CLI's JSON or prefix
  CHECK_FALSE(fs::exists(pkg));  // never a .pst without its module

  const auto none = pack_with(root / "no-such-paperboat", src, pkg);
  CHECK(none["ok"] == false);
  CHECK_THAT(none["error"].get<std::string>(), ContainsSubstring("install Paperboat"));
  CHECK_FALSE(fs::exists(pkg));
  fs::remove_all(root, ec);
}

namespace {
fs::path find_cli();  // below: the CLI built with these tests
}  // namespace

namespace {
// A stand-in for paperboat-station (PAPERBOAT_STATION): its command line to args.txt beside it, then it ends
fs::path fake_station_host(const fs::path& dir) {
  fs::create_directories(dir);
  const fs::path bin = dir / "paperboat-station";
  std::ofstream(bin) << "#!/usr/bin/env python3\nimport sys\n"
                        "open("
                     << nlohmann::json((dir / "args.txt").string()).dump()
                     << ", 'w').write('\\n'.join(sys.argv[1:]) + '\\n')\n";
  fs::permissions(bin, fs::perms::owner_all);
  return bin;
}

// A PATH with python3 and nothing else: no podman, no docker, no compiler, no CMake
fs::path python_only_path(const fs::path& dir) {
  fs::create_directories(dir);
  const auto which = core::ProcessRunner::run_sync({"sh", "-c", "command -v python3"});
  const fs::path python = which.stdout_text.substr(0, which.stdout_text.find('\n'));
  fs::create_symlink(fs::canonical(python), dir / "python3");
  return dir;
}
}  // namespace

TEST_CASE(
    "a C++ station starts in paperboat-station from its module: a current one with no podman or docker (paperboat#301)") {
  const fs::path root = fs::temp_directory_path() / ("pb_start_in_host_" + std::to_string(::getpid()));
  std::error_code ec;
  fs::remove_all(root, ec);
  const fs::path src = root / "dc-motor";
  fs::create_directories(src / "domain");
  std::ofstream(src / "station.toml")
      << "[station]\nformat = 0\nname = \"dc-motor\"\nversion = \"0.1.0\"\n"
         "language = \"cpp\"\nrun = \"build/dc-motor\"\ndescriptor = \"descriptor.toml\"\n";
  std::ofstream(src / "descriptor.toml") << "domain = \"motor\"\n";
  std::ofstream(src / "main.cpp") << "int main() {}\n";
  std::ofstream(src / "domain" / "motor.cpp") << "// motor\n";
  std::ofstream(src / "CMakeLists.txt") << "project(dc_motor CXX)\n";
  const fs::path tools = root / "bin", host = fake_station_host(root / "host");
  const fs::path builds = fake_paperboat(tools, "build", 2);
  const auto kept = [](const char* name) -> std::optional<std::string> {
    const char* v = std::getenv(name);
    return v ? std::optional<std::string>(v) : std::nullopt;
  };
  const auto path = kept("PATH"), runtime = kept("PAPERBOAT_RUNTIME_DIR");
  ::setenv("PAPERBOAT_RUNTIME_DIR", (root / "run").c_str(), 1);
  ::setenv("PAPERBOAT_STATION", host.c_str(), 1);
  const auto start = [&](const fs::path& paperboat, const fs::path& target = {}) {
    ::setenv("PAPERBOAT_BIN", paperboat.c_str(), 1);
    ::setenv("PATH", python_only_path(root / ("path-" + std::to_string(std::rand()))).c_str(), 1);
    fs::remove(host.parent_path() / "args.txt", ec);
    core::StationRunOptions opts;
    opts.port = 18731;
    const int code = core::StationManager::run_station(target.empty() ? src : target, opts);
    ::setenv("PATH", path ? path->c_str() : "/usr/bin:/bin", 1);
    return code;
  };
  const auto host_args = [&] { return lines_of(host.parent_path() / "args.txt"); };
  const auto calls = [&] { return lines_of(tools / "calls.txt"); };

  // no module yet: built once (the build image), then the host starts from it
  REQUIRE(start(builds) == 0);
  CHECK(calls().size() == 1);
  const std::vector<std::string> expected = {"--module",     (src / "build-wasm" / "station.wasm").string(),
                                             "--descriptor", (src / "descriptor.toml").string(),
                                             "--port",       "18731"};
  CHECK(host_args() == expected);

  // current: started as it is, with neither podman nor docker (nor a compiler) on the PATH; nothing is built
  const fs::path refuses = fake_paperboat(root / "no-podman", "no-podman");
  REQUIRE(start(refuses) == 0);
  CHECK(lines_of(root / "no-podman" / "calls.txt").empty());
  CHECK(host_args() == expected);
  CHECK_FALSE(fs::exists(src / "build"));  // nothing compiled natively

  // a .pst carrying its current module starts the same way, with neither podman nor docker: its unpacked module is
  // taken as it is (pack leaves station.wasm.json out; unpack writes it back from PACKAGE.json's module)
  const fs::path pkg = root / "dc-motor.pst";
  REQUIRE(pack_with(builds, src, pkg)["ok"] == true);
  CHECK(calls().size() == 1);  // the module was current: pack built nothing
  REQUIRE(start(refuses, pkg) == 0);
  CHECK(lines_of(root / "no-podman" / "calls.txt").empty());
  const auto pst_args = host_args();
  REQUIRE(pst_args.size() == expected.size());
  CHECK(pst_args[0] == "--module");
  CHECK(fs::path(pst_args[1]).filename() == "station.wasm");
  CHECK(fs::path(pst_args[1]).parent_path() != src / "build-wasm");  // the .pst's own, unpacked
  CHECK(fs::path(pst_args[3]).filename() == "descriptor.toml");
  // and again, from the same unpacked folder
  REQUIRE(start(refuses, pkg) == 0);
  CHECK(lines_of(root / "no-podman" / "calls.txt").empty());
  // and opened: a flow file naming the .pst, run headless by the CLI with a PATH of python3 only
  std::ofstream(root / "flow.psf")
      << nlohmann::json{{"paperboat", 1},
                        {"station", {{"name", "dc-motor"}, {"version", "0.1.0"}, {"path", "dc-motor.pst"}}},
                        {"flow", {{"nodes", nlohmann::json::array()}, {"edges", nlohmann::json::array()}}}}
             .dump();
  fs::remove(host.parent_path() / "args.txt", ec);
  ::setenv("PAPERBOAT_BIN", refuses.c_str(), 1);
  const auto opened = core::ProcessRunner::run_sync(
      {find_cli().string(), "open", (root / "flow.psf").string(), "--run", "--port", "18735"}, tk::find_repo_root(),
      {{"PATH", python_only_path(root / "path-open").string()}});
  INFO(opened.stdout_text << opened.stderr_text);
  CHECK(opened.exit_code == 0);
  CHECK(lines_of(root / "no-podman" / "calls.txt").empty());
  const auto open_args = host_args();
  REQUIRE(open_args.size() >= 2);
  CHECK(fs::path(open_args[1]).filename() == "station.wasm");
  CHECK(std::find(open_args.begin(), open_args.end(), "--run") != open_args.end());

  // stale (domain/ changed) and nothing to build it with: refused, with the cause and the fix
  std::ofstream(src / "domain" / "motor.cpp") << "// motor, changed\n";
  CHECK(start(refuses) != 0);
  CHECK(lines_of(root / "no-podman" / "calls.txt").size() == 1);
  CHECK_FALSE(fs::exists(host.parent_path() / "args.txt"));
  const auto failed = core::StationManager::list_starting_stations();
  REQUIRE_FALSE(failed.empty());
  CHECK_THAT(failed.back().error, ContainsSubstring("needs podman or docker"));
  CHECK_THAT(failed.back().error, ContainsSubstring("install podman"));

  // a module for station ABI 1 (built before 0.4) is built again, as a stale one is
  const fs::path old = fake_paperboat(root / "old", "build", 1);
  CHECK(start(old) != 0);  // the stand-in still builds ABI 1: never run
  CHECK_THAT(core::StationManager::list_starting_stations().back().error,
             ContainsSubstring("this Paperboat is too old"));
  REQUIRE(start(builds) == 0);
  CHECK(calls().size() == 2);

  // no station host at all: says how to get one
  ::unsetenv("PAPERBOAT_STATION");
  CHECK(start(root / "no-such-paperboat") != 0);
  CHECK_THAT(core::StationManager::list_starting_stations().back().error, ContainsSubstring("paperboat-station"));
  CHECK_THAT(core::StationManager::list_starting_stations().back().error, ContainsSubstring("install Paperboat"));

  // a Paperboat older than this Simplicial's minimum (0.4.0 has no station host): too old, not "install Paperboat"
  fs::create_directories(root / "pb040");
  std::ofstream(root / "pb040" / "paperboat")
      << "#!/bin/sh\n[ \"$1\" = --version ] && echo 'paperboat 0.4.0' && exit 0\nexit 2\n";
  fs::permissions(root / "pb040" / "paperboat", fs::perms::owner_all);
  CHECK(start(root / "pb040" / "paperboat") != 0);
  const std::string too_old = core::StationManager::list_starting_stations().back().error;
  CHECK_THAT(too_old, ContainsSubstring("Paperboat 0.4.0 is too old for this Simplicial"));
  CHECK_THAT(too_old, ContainsSubstring("install Paperboat 0.6.0 or newer"));
  CHECK_THAT(too_old, !ContainsSubstring("install Paperboat ("));

  ::unsetenv("PAPERBOAT_BIN");
  if (runtime) ::setenv("PAPERBOAT_RUNTIME_DIR", runtime->c_str(), 1);
  else ::unsetenv("PAPERBOAT_RUNTIME_DIR");
  fs::remove_all(root, ec);
}

// Paperboat's QA of P8 (B2): an example installed with a package is read-only, and its module was built into its own
// build-wasm/: "can't make …/build-wasm: Permission denied". A station whose folder can't be written (an example, or a
// read-only folder) keeps its module where its native build goes, in Simplicial's cache, never in its folder.
TEST_CASE("a read-only C++ station builds and keeps its module in the cache, not in its folder", "[station]") {
  const fs::path root = fs::temp_directory_path() / ("pb_module_read_only_" + std::to_string(::getpid()));
  std::error_code ec;
  fs::remove_all(root, ec);
  const fs::path src = root / "opt-01";
  fs::create_directories(src / "domain");
  std::ofstream(src / "station.toml")
      << "[station]\nformat = 0\nname = \"opt-01\"\nversion = \"0.1.0\"\n"
         "language = \"cpp\"\nrun = \"build/opt-01\"\ndescriptor = \"descriptor.toml\"\n";
  std::ofstream(src / "descriptor.toml") << "domain = \"opt\"\n";
  std::ofstream(src / "main.cpp") << "int main() {}\n";
  std::ofstream(src / "domain" / "opt.cpp") << "// opt\n";
  const auto read_only = [](const fs::path& d) {
    for (const auto& f : fs::recursive_directory_iterator(d))
      if (f.is_directory())
        fs::permissions(f.path(), fs::perms::owner_write | fs::perms::group_write | fs::perms::others_write,
                        fs::perm_options::remove);
    fs::permissions(d, fs::perms::owner_write | fs::perms::group_write | fs::perms::others_write,
                    fs::perm_options::remove);
  };
  read_only(src);  // as `paperboat package install` leaves an example: dr-xr-xr-x
  const fs::path tools = root / "bin", host = fake_station_host(root / "host");
  const fs::path builds = fake_paperboat(tools, "build", 2), refuses = fake_paperboat(root / "no-podman", "no-podman");
  const auto kept = [](const char* name) -> std::optional<std::string> {
    const char* v = std::getenv(name);
    return v ? std::optional<std::string>(v) : std::nullopt;
  };
  const auto path = kept("PATH"), runtime = kept("PAPERBOAT_RUNTIME_DIR"), home = kept("PAPERBOAT_HOME");
  ::setenv("PAPERBOAT_RUNTIME_DIR", (root / "run").c_str(), 1);
  ::setenv("PAPERBOAT_HOME", (root / "home").c_str(), 1);
  ::setenv("PAPERBOAT_STATION", host.c_str(), 1);
  const auto start = [&](const fs::path& paperboat) {
    ::setenv("PAPERBOAT_BIN", paperboat.c_str(), 1);
    ::setenv("PATH", python_only_path(root / ("path-" + std::to_string(std::rand()))).c_str(), 1);
    fs::remove(host.parent_path() / "args.txt", ec);
    core::StationRunOptions opts;
    opts.port = 18733;
    const int code = core::StationManager::run_station(src, opts);
    ::setenv("PATH", path ? path->c_str() : "/usr/bin:/bin", 1);
    return code;
  };
  const fs::path cached = core::examples::scratch(src) / "build-wasm";  // where its native build would go too
  CHECK_THAT(cached.string(), ContainsSubstring((root / "home").string()));

  // built once, into the cache: the station's own folder is untouched
  REQUIRE(start(builds) == 0);
  const auto calls = lines_of(tools / "calls.txt");
  REQUIRE(calls.size() == 1);
  CHECK(calls[0] == "module build " + src.string() + " --to " + cached.string());
  const auto args = lines_of(host.parent_path() / "args.txt");
  REQUIRE(args.size() >= 4);
  CHECK(args[1] == (cached / "station.wasm").string());
  CHECK(args[3] == (src / "descriptor.toml").string());  // its descriptor and files, read where they are
  CHECK_FALSE(fs::exists(src / "build-wasm"));

  // current in the cache: started as it is, nothing built
  REQUIRE(start(refuses) == 0);
  CHECK(lines_of(root / "no-podman" / "calls.txt").empty());
  CHECK(lines_of(host.parent_path() / "args.txt")[1] == (cached / "station.wasm").string());

  ::unsetenv("PAPERBOAT_BIN");
  ::unsetenv("PAPERBOAT_STATION");
  for (const auto& [name, was] : {std::pair{"PAPERBOAT_RUNTIME_DIR", runtime}, {"PAPERBOAT_HOME", home}})
    if (was) ::setenv(name, was->c_str(), 1);
    else ::unsetenv(name);
  fs::permissions(src, fs::perms::owner_all, fs::perm_options::add);
  fs::permissions(src / "domain", fs::perms::owner_all, fs::perm_options::add);
  fs::remove_all(root, ec);
}

TEST_CASE(
    "a C++ station that needs an optional toolkit starts from its module when the build image carries it, else natively, saying why (paperboat#392)") {
  const fs::path root = fs::temp_directory_path() / ("pb_start_toolkit_native_" + std::to_string(::getpid()));
  std::error_code ec;
  fs::remove_all(root, ec);
  // a checkout with the opencv toolkit installed, which paperboat lists as optional
  fs::create_directories(root / "engine" / "toolkit" / "opencv");
  std::ofstream(root / "commands.toml") << "";
  fs::create_directory_symlink(tk::find_repo_root() / "scripts",
                               root / "scripts");  // its package_station.py asks paperboat
  std::ofstream(root / "engine" / "toolkit" / "opencv" / "toolkit.toml") << "name = \"opencv\"\noptional = true\n";
  const std::string listed = "[[toolkits]]\nname = \"opencv\"\nkind = \"optional\"\ndescription = \"OpenCV\"\n";
  // a station that needs it, already built natively (build/vision): it writes down its arguments and its reason
  const fs::path src = root / "vision";
  fs::create_directories(src / "build");
  std::ofstream(src / "station.toml")
      << "[station]\nformat = 0\nname = \"vision\"\nversion = \"0.1.0\"\n"
         "language = \"cpp\"\nrun = \"build/vision\"\ndescriptor = \"descriptor.toml\"\n";
  std::ofstream(src / "descriptor.toml") << "domain = \"vision\"\n";
  std::ofstream(src / "toolkit_requirements.toml") << "toolkits = [\"opencv\"]\n";
  std::ofstream(src / "main.cpp") << "int main() {}\n";  // its module's sources
  std::ofstream(src / "CMakeLists.txt") << "project(vision CXX)\n";
  fs::create_directories(src / "domain");
  std::ofstream(src / "domain" / "vision.cpp") << "// vision\n";
  std::ofstream(src / "build" / "vision")
      << "#!/bin/sh\necho \"$@\" > " << (root / "native.txt").string() << "\n"
      << "printf '%s' \"$PAPERBOAT_STATION_NATIVE\" > " << (root / "why.txt").string() << "\n";
  fs::permissions(src / "build" / "vision", fs::perms::owner_all);
  const fs::path host = fake_station_host(root / "host");
  // a paperboat whose `module toolkits --json` says `answer` (exiting with `code`), and builds nothing
  const auto paperboat = [&](const std::string& name, const nlohmann::json& answer, int code) {
    fs::create_directories(root / name);
    const fs::path bin = root / name / "paperboat";
    std::ofstream(bin) << "#!/bin/sh\ncat <<'EOF'\n" << answer.dump() << "\nEOF\nexit " << code << "\n";
    fs::permissions(bin, fs::perms::owner_all);
    return stand_in::paperboat(root / name, listed, bin);
  };
  const auto kept = [](const char* name) -> std::optional<std::string> {
    const char* v = std::getenv(name);
    return v ? std::optional<std::string>(v) : std::nullopt;
  };
  const auto repo = kept("PAPERBOAT_ROOT"), runtime = kept("PAPERBOAT_RUNTIME_DIR"), bin = kept("PAPERBOAT_BIN");
  ::setenv("PAPERBOAT_ROOT", root.c_str(), 1);  // this checkout, with its toolkit installed
  ::setenv("PAPERBOAT_STATION", host.c_str(), 1);
  ::setenv("PAPERBOAT_RUNTIME_DIR", (root / "run").c_str(), 1);
  const auto start = [&](const fs::path& with, bool build = false) {  // natively, it's built already
    ::setenv("PAPERBOAT_BIN", with.c_str(), 1);
    for (const char* f : {"native.txt", "why.txt"}) fs::remove(root / f, ec);
    fs::remove(root / "host" / "args.txt", ec);
    core::StationRunOptions opts;
    opts.port = 18732;
    opts.build = build;
    return core::StationManager::run_station(src, opts);
  };
  const auto why = [&] {
    std::ifstream in(root / "why.txt");
    return std::string(std::istreambuf_iterator<char>(in), {});
  };

  SECTION("no Paperboat here: the reason says it isn't installed") {
    CHECK(start(root / "no-such" / "paperboat") == 0);
    CHECK(lines_of(root / "native.txt") == std::vector<std::string>{"--port 18732"});
    CHECK_THAT(why(), ContainsSubstring("it needs the opencv toolkit, and Paperboat isn't installed here"));
    CHECK_THAT(why(), ContainsSubstring((root / "no-such" / "paperboat").string()));
    CHECK_THAT(why(), ContainsSubstring("build image links it into the station's module"));
    CHECK_THAT(why(), !ContainsSubstring("links no toolkits"));
  }
  SECTION("a Paperboat without `module toolkits` (0.4.0): its build image links none") {
    CHECK(start(paperboat(
              "old", {{"error", "no command 'module toolkits' · module has build: paperboat help lists them"}}, 2)) ==
          0);
    CHECK(lines_of(root / "native.txt") == std::vector<std::string>{"--port 18732"});  // its own binary
    CHECK_FALSE(fs::exists(root / "host" / "args.txt"));  // not the station host
    CHECK_THAT(why(), ContainsSubstring("it needs the opencv toolkit"));
    CHECK_THAT(why(), ContainsSubstring("links no toolkits"));
  }
  SECTION("a build image that doesn't carry it: the reason names it") {
    CHECK(start(paperboat("lacks", {{"toolkits", nlohmann::json::array()}, {"missing", {"opencv"}}}, 0)) == 0);
    CHECK(lines_of(root / "native.txt") == std::vector<std::string>{"--port 18732"});
    CHECK_FALSE(fs::exists(root / "host" / "args.txt"));
    CHECK(why() ==
          "It runs natively, not from its module: it needs the opencv toolkit, which Paperboat's build image "
          "doesn't carry yet");
  }
  SECTION("Paperboat can't say: natively, with its error") {
    CHECK(start(paperboat("broken", {{"error", "registry unreadable"}}, 1)) == 0);
    CHECK(lines_of(root / "native.txt") == std::vector<std::string>{"--port 18732"});
    CHECK_THAT(why(), ContainsSubstring("registry unreadable"));
  }
  SECTION("named only in station.toml's toolkits: read as toolkit_requirements.toml is, so the same reason") {
    fs::remove(src / "toolkit_requirements.toml");
    std::ofstream(src / "station.toml")
        << "[station]\nformat = 0\nname = \"vision\"\nversion = \"0.1.0\"\n"
           "language = \"cpp\"\nrun = \"build/vision\"\ndescriptor = \"descriptor.toml\"\n"
           "toolkits = [\"opencv\", \"__all__\"]\n";
    CHECK(tk::load_toolkit_requirements(src, tk::list_toolkits(root, src)) == std::vector<std::string>{"opencv"});
    CHECK(start(paperboat("lacks2", {{"toolkits", nlohmann::json::array()}, {"missing", {"opencv"}}}, 0)) == 0);
    CHECK(lines_of(root / "native.txt") == std::vector<std::string>{"--port 18732"});
    CHECK(why() ==
          "It runs natively, not from its module: it needs the opencv toolkit, which Paperboat's build image "
          "doesn't carry yet");
  }
  SECTION("named only in the descriptor station.toml names, as paperboat reads it: the same reason") {
    fs::remove(src / "toolkit_requirements.toml");
    std::ofstream(src / "station.toml")
        << "[station]\nformat = 0\nname = \"vision\"\nversion = \"0.1.0\"\n"
           "language = \"cpp\"\nrun = \"build/vision\"\ndescriptor = \"tracker.toml\"\n";
    std::ofstream(src / "tracker.toml") << "domain = \"vision\"\nimport = [\"base\", \"opencv\"]\n";
    CHECK(tk::load_toolkit_requirements(src, tk::list_toolkits(root, src)) == std::vector<std::string>{"opencv"});
    fs::remove(src / "tracker.toml");
  }
  SECTION("check and pack take the build image's toolkits, as the start does: none installed here (paperboat#392)") {
    fs::remove_all(root / "engine" / "toolkit" / "opencv");
    const fs::path builds = fake_paperboat(root / "carries", "build", 2);  // its `module toolkits`: none missing
    ::setenv("PAPERBOAT_BIN", builds.c_str(), 1);
    const auto checked = core::StationManager::check_station(src, /*fast=*/true);
    for (const auto& e : checked.errors) UNSCOPED_INFO(e);
    CHECK(checked.ok);
    CHECK(checked.missing_toolkits.empty());
    const auto packed = core::StationManager::pack_station(src, root / "vision.pst", /*fast=*/true);
    for (const auto& e : packed.errors) UNSCOPED_INFO(e);
    CHECK(packed.ok);
    // natively (the image lacks it), the toolkit must be installed here: check still says which
    ::setenv("PAPERBOAT_BIN",
             paperboat("lacks3", {{"toolkits", nlohmann::json::array()}, {"missing", {"opencv"}}}, 0).c_str(), 1);
    const auto native = core::StationManager::check_station(src, /*fast=*/true);
    CHECK_FALSE(native.ok);
    CHECK(native.missing_toolkits == std::vector<std::string>{"opencv"});
  }
  SECTION("a build image that carries it: from its module, with the toolkit not installed here") {
    fs::remove_all(root / "engine" / "toolkit" / "opencv");
    const fs::path builds = fake_paperboat(root / "carries", "build", 2);  // its `module toolkits`: none missing
    CHECK(start(builds, /*build=*/true) == 0);  // its module, built once in the image
    CHECK_FALSE(fs::exists(root / "native.txt"));
    const auto args = lines_of(root / "host" / "args.txt");
    REQUIRE(args.size() >= 2);
    CHECK(args[1] == (src / "build-wasm" / "station.wasm").string());
  }

  ::unsetenv("PAPERBOAT_STATION");
  const auto put_back = [](const char* name, const std::optional<std::string>& v) {
    v ? (void)::setenv(name, v->c_str(), 1) : (void)::unsetenv(name);
  };
  put_back("PAPERBOAT_ROOT", repo);
  put_back("PAPERBOAT_RUNTIME_DIR", runtime);
  put_back("PAPERBOAT_BIN", bin);
  fs::remove_all(root, ec);
}

TEST_CASE(
    "a station that runs an FMU (Articula's FMU path) doesn't start, check or pack: it names the export that makes it again (articula#186)") {
  const fs::path root = fs::temp_directory_path() / ("pb_start_fmu_" + std::to_string(::getpid()));
  std::error_code ec;
  fs::remove_all(root, ec);
  // Articula 0.1.1's export: an FMU it loads from PAPERBOAT_FMU_DIR; 0.2.0 and 0.3.0's add a `native` line
  const auto station = [&](const std::string& name, const std::string& extra) {
    const fs::path src = root / name;
    fs::create_directories(src / "build");
    fs::create_directories(src / "fmu");
    fs::create_directories(src / "domain");
    std::ofstream(src / "station.toml") << "[station]\n"
                                        << extra << "format = 0\nname = \"" << name
                                        << "\"\nversion = \"0.1.0\"\n"
                                           "language = \"cpp\"\nrun = \"build/"
                                        << name << "\"\ndescriptor = \"descriptor.toml\"\n";
    std::ofstream(src / "descriptor.toml") << "domain = \"motor\"\n";
    std::ofstream(src / "CMakeLists.txt") << "project(motor CXX)\n";
    std::ofstream(src / "main.cpp") << "int main() {}\n";
    std::ofstream(src / "domain" / "motor.cpp") << "const char* dir = PAPERBOAT_FMU_DIR;\n";
    std::ofstream(src / "fmu" / "MotorViz.fmu") << "PK";
    std::ofstream(src / "build" / name) << "#!/bin/sh\necho \"$@\" > " << (root / "native.txt").string() << "\n";
    fs::permissions(src / "build" / name, fs::perms::owner_all);
    return src;
  };
  const fs::path old = station("motor-viz", "");
  const fs::path marked = station("ends", "native = \"Ends takes the FMU path, which can't be packed into a .pst\"\n");
  const fs::path host = fake_station_host(root / "host");
  const auto kept = [](const char* name) -> std::optional<std::string> {
    const char* v = std::getenv(name);
    return v ? std::optional<std::string>(v) : std::nullopt;
  };
  const auto runtime = kept("PAPERBOAT_RUNTIME_DIR");
  ::setenv("PAPERBOAT_RUNTIME_DIR", (root / "run").c_str(), 1);
  ::setenv("PAPERBOAT_STATION", host.c_str(), 1);

  const std::string said =
      "It runs an FMU (fmu/MotorViz.fmu), which Simplicial doesn't run: a station runs from its "
      "WebAssembly module, and an FMU is native code. Export it again on the equations "
      "path, with Articula 0.4.0 or newer: articula export --from-pst ";
  CHECK(core::StationManager::fmu_refusal(old, root / "MotorViz.pst") == said + (root / "MotorViz.pst").string());
  CHECK(core::StationManager::fmu_refusal(old) == said + "<its .pst>");
  CHECK(core::StationManager::fmu_refusal(marked) == said + "<its .pst>");
  CHECK(core::StationManager::fmu_refusal(root / "host").empty());
  CHECK(core::StationManager::fmu_refusal(root / "with spaces", "/a b/Motor.pst").empty());  // no FMU there
  // its own path, quoted for a shell when it must be
  fs::create_directories(root / "with spaces");
  fs::copy(old, root / "with spaces", fs::copy_options::recursive);
  CHECK(core::StationManager::fmu_refusal(root / "with spaces", "/a b/Motor.pst") == said + "'/a b/Motor.pst'");
  // the `native` line is read no more: the station.toml is only a station.toml
  CHECK(core::StationManager::native_reason(marked, core::StationManager::load_manifest(marked)).empty());

  // a .pst of one, as Articula 0.1 packed it (no module): it's named in the refusal, for the export to read
  const fs::path pst = root / "MotorViz.pst";
  const auto packer =
      core::ProcessRunner::run_sync({"python3", (tk::find_repo_root() / "scripts" / "package_station.py").string(),
                                     "pack", "--dir", old.string(), "--out", pst.string(), "--native", "an FMU"});
  INFO(packer.stdout_text << packer.stderr_text);
  REQUIRE(fs::is_regular_file(pst));
  {
    core::StationRunOptions opts;
    opts.port = 18733;
    opts.build = false;
    const auto home = kept("HOME");  // it unpacks into ~/.paperboat/stations: this test's own
    ::setenv("HOME", root.c_str(), 1);
    CHECK(core::StationManager::run_station(pst, opts) != 0);
    home ? (void)::setenv("HOME", home->c_str(), 1) : (void)::unsetenv("HOME");
    // the page waiting on its port reads why (`/__paperboat/status`), not "retrying" for good (QA B3)
    const auto starts = core::StationManager::list_starting_stations();
    const auto refused = std::ranges::find_if(starts, [](const core::StartingStation& s) { return s.port == 18733; });
    REQUIRE(refused != starts.end());
    CHECK(refused->state == "failed");
    CHECK(refused->error == said + pst.string());
    CHECK_FALSE(fs::exists(root / "native.txt"));
    const auto checked = core::StationManager::check_station(pst, /*fast=*/true);
    CHECK_FALSE(checked.ok);
    REQUIRE_FALSE(checked.errors.empty());
    CHECK(checked.errors.back() == said + pst.string());
  }

  for (const fs::path& src : {old, marked}) {
    core::StationRunOptions opts;
    opts.port = 18733;
    opts.build = false;  // built already, natively: it isn't run
    CHECK(core::StationManager::run_station(src, opts) != 0);
    CHECK_FALSE(fs::exists(root / "native.txt"));
    CHECK_FALSE(fs::exists(root / "host" / "args.txt"));
    CHECK_FALSE(fs::exists(src / "build-wasm"));

    const auto checked = core::StationManager::check_station(src, /*fast=*/true);
    CHECK_FALSE(checked.ok);
    REQUIRE_FALSE(checked.errors.empty());
    CHECK(checked.errors.back() == said + "<its .pst>");

    const auto packed = core::StationManager::pack_station(src, root / "out.pst", /*fast=*/true);
    CHECK_FALSE(packed.ok);
    CHECK_FALSE(fs::exists(root / "out.pst"));
  }

  ::unsetenv("PAPERBOAT_STATION");
  const auto put_back = [](const char* name, const std::optional<std::string>& v) {
    v ? (void)::setenv(name, v->c_str(), 1) : (void)::unsetenv(name);
  };
  put_back("PAPERBOAT_RUNTIME_DIR", runtime);
  fs::remove_all(root, ec);
}

TEST_CASE("check's golden runs the command the station runs from (its module in the station host), not build/<run>") {
  const fs::path root = fs::temp_directory_path() / ("pb_golden_module_" + std::to_string(::getpid()));
  std::error_code ec;
  fs::remove_all(root, ec);
  const fs::path src = root / "tank";
  fs::create_directories(src);
  std::ofstream(src / "station.toml")
      << "[station]\nformat = 0\nname = \"tank\"\nversion = \"0.1.0\"\nlanguage = \"cpp\"\n"
         "run = \"build/tank\"\ndescriptor = \"descriptor.toml\"\n[test]\ngolden = \"expected.json\"\n";
  std::ofstream(src / "expected.json") << R"({"status": "done", "signals": {"level": [2.5, 1e-9]}})";
  // the station host, standing in: what golden runs it with, then a run's messages; no build/tank anywhere
  const fs::path host = root / "paperboat-station";
  std::ofstream(host) << "#!/bin/sh\necho \"$@\" > " << (root / "args.txt").string()
                      << "\n"
                         "echo '{\"type\": \"signal\", \"node\": \"level\", \"t\": 1, \"v\": 2.5}'\n"
                         "echo '{\"type\": \"run.finished\", \"run\": \"r1\", \"status\": \"done\"}'\n";
  fs::permissions(host, fs::perms::owner_all);
  const nlohmann::json command = {host.string(), "--module", (src / "build-wasm" / "station.wasm").string()};
  const auto golden = [&](const std::vector<std::string>& extra) {
    std::vector<std::string> args = {"python3", (tk::find_repo_root() / "protocol" / "golden.py").string(),
                                     src.string()};
    args.insert(args.end(), extra.begin(), extra.end());
    return core::ProcessRunner::run_sync(args, tk::find_repo_root());
  };
  const auto natively = golden({});
  CHECK(natively.exit_code != 0);
  CHECK_THAT(natively.stdout_text, ContainsSubstring("not built: build/tank"));
  const auto hosted = golden({"--command", command.dump()});
  INFO(hosted.stdout_text << hosted.stderr_text);
  CHECK(hosted.exit_code == 0);
  CHECK_THAT(hosted.stdout_text, ContainsSubstring("ok   tank"));
  CHECK(lines_of(root / "args.txt") ==
        std::vector<std::string>{"--module " + (src / "build-wasm" / "station.wasm").string() + " --run"});
  fs::remove_all(root, ec);
}

TEST_CASE(
    "simplicial pack passes on what the module build says as it goes: the image's first pull, then the build (paperboat#300)") {
  const fs::path root = fs::temp_directory_path() / "pb_pack_build_progress";
  std::error_code ec;
  fs::remove_all(root, ec);
  const fs::path src = root / "dc-motor", pkg = root / "dc-motor.pst";
  fs::create_directories(src / "domain");
  std::ofstream(src / "station.toml")
      << "[station]\nformat = 0\nname = \"dc-motor\"\nversion = \"0.1.0\"\n"
         "language = \"cpp\"\nrun = \"build/dc-motor\"\ndescriptor = \"descriptor.toml\"\n";
  std::ofstream(src / "descriptor.toml") << "domain = \"motor\"\n";
  std::ofstream(src / "main.cpp") << "int main() {}\n";
  std::ofstream(src / "domain" / "motor.cpp") << "// motor\n";
  std::ofstream(src / "CMakeLists.txt") << "project(dc_motor CXX)\n";
  const fs::path bin = fake_paperboat(root / "bin", "build");
  ::setenv("PAPERBOAT_BIN", bin.c_str(), 1);
  std::vector<std::string> lines;
  const auto packed = core::StationManager::pack_station(src, pkg, /*fast=*/true, {}, false,
                                                         [&](const std::string& line) { lines.push_back(line); });
  ::unsetenv("PAPERBOAT_BIN");
  for (const auto& e : packed.errors) UNSCOPED_INFO(e);
  REQUIRE(packed.ok);
  CHECK(std::ranges::find(lines, "pulling paperboat-runtime-wasm-build…") != lines.end());
  CHECK(std::ranges::find(lines, "building dc-motor's module in the build image…") != lines.end());
  fs::remove_all(root, ec);
}

TEST_CASE(
    "pack of a C++ station that runs natively packs no module, with its reason, as the start decides (paperboat#392)") {
  const fs::path root = fs::temp_directory_path() / ("pb_pack_native_" + std::to_string(::getpid()));
  std::error_code ec;
  fs::remove_all(root, ec);
  // a checkout with the opencv toolkit installed, which paperboat lists as optional
  fs::create_directories(root / "engine" / "toolkit" / "opencv");
  std::ofstream(root / "commands.toml") << "";
  fs::create_directory_symlink(tk::find_repo_root() / "scripts", root / "scripts");
  std::ofstream(root / "engine" / "toolkit" / "opencv" / "toolkit.toml") << "name = \"opencv\"\noptional = true\n";
  // a paperboat whose build image doesn't carry opencv: `module toolkits` says so; every other call is logged and fails
  fs::create_directories(root / "bin");
  const fs::path paperboat = root / "bin" / "paperboat";
  std::ofstream(paperboat)
      << "#!/bin/sh\nif [ \"$1 $2\" = 'module toolkits' ]; then echo '{\"toolkits\": [], \"missing\": [\"opencv\"]}'; exit 0; fi\n"
         "echo \"$@\" >> "
      << (root / "calls.txt").string() << "\necho 'paperboat: no module here' >&2\nexit 1\n";
  fs::permissions(paperboat, fs::perms::owner_all);
  const fs::path listing = stand_in::paperboat(
      root / "listing", "[[toolkits]]\nname = \"opencv\"\nkind = \"optional\"\ndescription = \"OpenCV\"\n", paperboat);
  const auto kept = [](const char* name) -> std::optional<std::string> {
    const char* v = std::getenv(name);
    return v ? std::optional<std::string>(v) : std::nullopt;
  };
  const auto repo = kept("PAPERBOAT_ROOT"), bin = kept("PAPERBOAT_BIN");
  ::setenv("PAPERBOAT_ROOT", root.c_str(), 1);
  ::setenv("PAPERBOAT_BIN", listing.c_str(), 1);
  const auto station = [&](const std::string& name, const std::string& extra, const std::string& reqs) {
    const fs::path d = root / name;
    fs::create_directories(d / "domain");
    fs::create_directories(d / "build-wasm");
    std::ofstream(d / "station.toml") << "[station]\n"
                                      << extra << "format = 0\nname = \"" << name
                                      << "\"\nversion = \"0.1.0\"\n"
                                         "language = \"cpp\"\nrun = \"build/"
                                      << name << "\"\ndescriptor = \"descriptor.toml\"\n";
    std::ofstream(d / "descriptor.toml") << "domain = \"" << name << "\"\n";
    std::ofstream(d / "main.cpp") << "int main() {}\n";
    std::ofstream(d / "domain" / "model.cpp") << "// model\n";
    std::ofstream(d / "CMakeLists.txt") << "project(native CXX)\n";
    std::ofstream(d / "build-wasm" / "station.wasm") << "a stale module";
    if (!reqs.empty()) std::ofstream(d / "toolkit_requirements.toml") << reqs;
    return d;
  };
  const auto package_json = [](const fs::path& pst) {
    const auto r = core::ProcessRunner::run_sync(
        {"python3", "-c", "import sys, zipfile; print(zipfile.ZipFile(sys.argv[1]).read('PACKAGE.json').decode())",
         pst.string()});
    return nlohmann::json::parse(r.stdout_text);
  };

  SECTION("a toolkit the build image doesn't carry") {
    const fs::path src = station("vision", "", "toolkits = [\"opencv\"]\n");
    const auto packed = core::StationManager::pack_station(src, root / "vision.pst", /*fast=*/true);
    for (const auto& e : packed.errors) UNSCOPED_INFO(e);
    REQUIRE(packed.ok);
    CHECK(packed.native ==
          "It runs natively, not from its module: it needs the opencv toolkit, which Paperboat's build image "
          "doesn't carry yet");
    CHECK_FALSE(fs::exists(root / "calls.txt"));
    const auto meta = package_json(root / "vision.pst");
    CHECK(meta["native"] == packed.native);
    CHECK_FALSE(meta.contains("module"));
    // and it unpacks and verifies as any .pst
    CHECK(core::StationManager::unpack_station(root / "vision.pst", root / "vision-unpacked", /*verify=*/true).ok);
  }
  SECTION("one that runs from its module still builds it: the image's failure is pack's") {
    const fs::path src = station("plain", "", "");
    const auto packed = core::StationManager::pack_station(src, root / "plain.pst", /*fast=*/true);
    CHECK_FALSE(packed.ok);
    CHECK(packed.native.empty());
    CHECK(lines_of(root / "calls.txt").size() == 1);
  }

  const auto put_back = [](const char* name, const std::optional<std::string>& v) {
    v ? (void)::setenv(name, v->c_str(), 1) : (void)::unsetenv(name);
  };
  put_back("PAPERBOAT_ROOT", repo);
  put_back("PAPERBOAT_BIN", bin);
  fs::remove_all(root, ec);
}

TEST_CASE("a .pst carries the station's module, station.wasm, with its sha256, ABI and build in PACKAGE.json (#256)") {
  const fs::path src = fs::temp_directory_path() / "pb_pst_module_station";
  const fs::path pkg = fs::temp_directory_path() / "pb_pst_module.pst";
  const fs::path out = fs::temp_directory_path() / "pb_pst_module_unpacked";
  std::error_code ec;
  fs::remove_all(src, ec);
  fs::remove(pkg, ec);
  fs::remove_all(out, ec);
  fs::remove_all(out.string() + "_tampered", ec);
  fs::create_directories(src / "build-wasm");
  std::ofstream(src / "station.toml")
      << "[station]\nformat = 0\nname = \"tank\"\nversion = \"0.2.0\"\n"
         "language = \"python\"\nrun = \"server.py\"\ndescriptor = \"descriptor.toml\"\n";
  std::ofstream(src / "descriptor.toml") << "domain = \"tank\"\nimport = [\"math\"]\n";
  std::ofstream(src / "server.py") << "\n";
  // the module's sources: main.cpp and everything under domain/
  fs::create_directories(src / "domain");
  std::ofstream(src / "main.cpp") << "int main() {}\n";
  std::ofstream(src / "domain" / "tank.cpp") << "// tank\n";
  // their hash as the module build writes it: sha256 of "<path> <sha256>\n" per file, by path
  const auto sources_hash = [&] {
    const auto h = packer_python(
        "import hashlib\n"
        "d = pathlib.Path(sys.argv[1]); f = lambda r: hashlib.sha256((d / r).read_bytes()).hexdigest()\n"
        "print(hashlib.sha256(''.join(f'{r} {f(r)}\\n' for r in ['domain/tank.cpp', 'main.cpp']).encode()).hexdigest())",
        {src.string()});
    return h.substr(0, h.find('\n'));
  };
  const std::string sources = sources_hash();
  REQUIRE(sources.size() == 64);
  // where scripts/build_station_module.sh puts it, with what its build wrote beside it and its build junk
  std::ofstream(src / "build-wasm" / "station.wasm", std::ios::binary) << std::string("\0asm\1\0\0\0module", 14);
  const auto module_sha = [&] {
    const auto h = packer_python("print(p.sha256_file(pathlib.Path(sys.argv[1])))",
                                 {(src / "build-wasm" / "station.wasm").string()});
    return h.substr(0, h.find('\n'));
  };
  const std::string built_sha = module_sha();
  // what the build writes: the module's own sha256 too (#303)
  const auto about = [&](const std::string& hash, const std::string& sha = "", int abi = 2) {
    std::ofstream(src / "build-wasm" / "station.wasm.json")
        << R"({"abi": )" << abi << R"(, "build_image": "wasi-sdk-34.0 + paperboat 0.1.7", "sources": ")" << hash
        << R"(", "sha256": ")" << (sha.empty() ? built_sha : sha) << "\"}";
  };
  about(sources);
  std::ofstream(src / "build-wasm" / "CMakeCache.txt") << "junk\n";
  // a Paperboat that says no build image's digest (0.5.0): the module's made-up image is current
  const UsePaperboat paperboat(fake_paperboat(fs::temp_directory_path() / "pb_pst_module_paperboat", "no-podman"));

  const auto packed = core::StationManager::pack_station(src, pkg, /*fast=*/true);
  INFO((packed.errors.empty() ? std::string() : packed.errors.front()));
  REQUIRE(packed.ok);
  const auto meta = nlohmann::json::parse(packer_python(
      "z = zipfile.ZipFile(sys.argv[1]); print(json.dumps({'meta': json.loads(z.read('PACKAGE.json')), 'names': sorted(z.namelist())}))",
      {pkg.string()}));
  CHECK(meta["meta"]["format"] == 0);  // older readers ignore the new key
  CHECK(meta["names"] == nlohmann::json::array({"PACKAGE.json", "descriptor.toml", "domain/tank.cpp", "main.cpp",
                                                "server.py", "station.toml", "station.wasm"}));
  const auto& module = meta["meta"]["module"];
  CHECK(module["path"] == "station.wasm");
  CHECK(module["abi"] == 2);
  CHECK(module["build_image"] == "wasi-sdk-34.0 + paperboat 0.1.7");
  CHECK(module["sources"] == sources);
  const auto sha = packer_python("print(p.sha256_file(pathlib.Path(sys.argv[1])))",
                                 {(src / "build-wasm" / "station.wasm").string()});
  CHECK(module["sha256"] == sha.substr(0, sha.find('\n')));

  // info shows it; unpack --verify checks it
  const auto info = nlohmann::json::parse(
      packer_python("print(json.dumps(p.cmd_info([pathlib.Path(sys.argv[1])])))", {pkg.string()}));
  CHECK(info["stations"][0]["module"] == module);
  REQUIRE(core::StationManager::unpack_station(pkg, out, /*verify=*/true).ok);
  CHECK(fs::is_regular_file(out / "station.wasm"));

  // a module whose bytes aren't the ones PACKAGE.json names is refused, whatever its files list says
  const auto tampered = packer_python(
      "src, dst = sys.argv[1], sys.argv[2]\n"
      "with zipfile.ZipFile(src) as a, zipfile.ZipFile(dst, 'w') as b:\n"
      "    meta = json.loads(a.read('PACKAGE.json')); meta['files'] = [f for f in meta['files'] if f['path'] != 'station.wasm']\n"
      "    b.writestr('PACKAGE.json', json.dumps(meta))\n"
      "    for n in a.namelist():\n"
      "        if n != 'PACKAGE.json': b.writestr(n, b'\\0asm other' if n == 'station.wasm' else a.read(n))\n"
      "print(json.dumps(p.cmd_unpack(pathlib.Path(dst), pathlib.Path(sys.argv[3]), True)))",
      {pkg.string(), pkg.string() + ".tampered.pst", out.string() + "_tampered"});
  CHECK_THAT(tampered, ContainsSubstring("the module station.wasm"));
  CHECK_FALSE(fs::exists(out.string() + "_tampered"));

  // a module whose bytes changed after its build (patched, swapped) isn't packed, nor one whose build didn't say its
  // sha256 (#303): pack says how to rebuild it
  std::ofstream(src / "build-wasm" / "station.wasm", std::ios::binary) << std::string("\0asm\1\0\0\0modulE", 14);
  const auto patched = core::StationManager::pack_station(src, pkg, /*fast=*/true);
  CHECK_FALSE(patched.ok);
  REQUIRE_FALSE(patched.errors.empty());
  CHECK_THAT(patched.errors.front(), ContainsSubstring("changed since it was built"));
  CHECK_THAT(patched.errors.front(), ContainsSubstring("paperboat module build"));
  std::ofstream(src / "build-wasm" / "station.wasm", std::ios::binary) << std::string("\0asm\1\0\0\0module", 14);
  std::ofstream(src / "build-wasm" / "station.wasm.json")
      << R"({"abi": 2, "build_image": "wasi-sdk-34.0 + paperboat 0.1.7", "sources": ")" << sources << "\"}";
  const auto unsaid = core::StationManager::pack_station(src, pkg, /*fast=*/true);
  CHECK_FALSE(unsaid.ok);
  REQUIRE_FALSE(unsaid.errors.empty());
  CHECK_THAT(unsaid.errors.front(), ContainsSubstring("sha256"));
  // a module built for station ABI 1 (an image before 0.4.0-dev-r1) is never packed: pack says how to rebuild it
  about(sources, "", 1);
  const auto old_abi = core::StationManager::pack_station(src, pkg, /*fast=*/true);
  CHECK_FALSE(old_abi.ok);
  REQUIRE_FALSE(old_abi.errors.empty());
  CHECK_THAT(old_abi.errors.front(), ContainsSubstring("built for ABI 1, older than this engine's 2"));
  CHECK_THAT(old_abi.errors.front(), ContainsSubstring("paperboat module build"));
  about(sources);
  REQUIRE(core::StationManager::pack_station(src, pkg, /*fast=*/true).ok);

  // a module built from other sources than the station's now (domain/ changed since) is never packed: pack says
  // how to rebuild it
  std::ofstream(src / "domain" / "tank.cpp") << "// tank, changed\n";
  const auto stale = core::StationManager::pack_station(src, pkg, /*fast=*/true);
  CHECK_FALSE(stale.ok);
  REQUIRE_FALSE(stale.errors.empty());
  CHECK_THAT(stale.errors.front(), ContainsSubstring("paperboat module build"));
  std::ofstream(src / "domain" / "extra.cpp") << "\n";  // a file added: stale too
  about(sources_hash());
  CHECK_FALSE(core::StationManager::pack_station(src, pkg, /*fast=*/true).ok);
  fs::remove(src / "domain" / "extra.cpp");
  about(sources_hash());
  REQUIRE(core::StationManager::pack_station(src, pkg, /*fast=*/true).ok);  // rebuilt: packed

  // a module with nothing to say what it is (built by hand) isn't packed
  fs::remove(src / "build-wasm" / "station.wasm.json");
  const auto bare = core::StationManager::pack_station(src, pkg, /*fast=*/true);
  CHECK_FALSE(bare.ok);
  REQUIRE_FALSE(bare.errors.empty());
  CHECK_THAT(bare.errors.front(), ContainsSubstring("station.wasm.json"));

  // a station without a module packs as before: no module key
  fs::remove_all(src / "build-wasm");
  REQUIRE(core::StationManager::pack_station(src, pkg, /*fast=*/true).ok);
  CHECK(packer_python("print('module' in json.loads(zipfile.ZipFile(sys.argv[1]).read('PACKAGE.json')))",
                      {pkg.string()}) == "False\n");

  fs::remove_all(src, ec);
  fs::remove(pkg, ec);
  fs::remove(pkg.string() + ".tampered.pst", ec);
  fs::remove_all(out, ec);
  fs::remove_all(out.string() + "_tampered", ec);
}

TEST_CASE("WaveSpinner starts and stops cleanly") {
  paperboat::tui::WaveSpinner spinner("Building something...");
  spinner.start();
  std::this_thread::sleep_for(std::chrono::milliseconds(50));
  spinner.set_message("Still building...");
  std::this_thread::sleep_for(std::chrono::milliseconds(50));
  spinner.stop(true, "Build succeeded");
  CHECK(true);
}

TEST_CASE("render_banner non-interactive executes cleanly without exception") {
  CHECK_NOTHROW(paperboat::tui::render_banner(false));
}

TEST_CASE("check_station reports each stage as it starts and ends") {
  const fs::path dir = fs::temp_directory_path() / "pb_check_progress";
  fs::remove_all(dir);
  fs::create_directories(dir);
  std::ofstream(dir / "station.toml") << "[station]\nformat = 0\nname = \"probe\"\nlanguage = \"python\"\n"
                                         "run = \"server.py\"\ndescriptor = \"descriptor.toml\"\n";
  std::ofstream(dir / "descriptor.toml") << "domain = \"probe\"\nimport = [\"math\"]\n";
  std::ofstream(dir / "server.py") << "\n";

  std::vector<std::string> events;
  const auto res = core::StationManager::check_station(dir, /*fast=*/true, [&](const core::CheckStep& s, bool done) {
    events.push_back(s.name + (done ? (s.skipped ? ":skipped" : ":done") : ":start"));
  });
  CHECK(res.ok);
  CHECK(events == std::vector<std::string>{"manifest:start", "manifest:done", "catalog:start", "catalog:done",
                                           "smoke:skipped", "golden:skipped"});
  fs::remove_all(dir);
}

TEST_CASE("resolve_station_dir finds an installed toolkit example by prefix and number") {
  const fs::path root = fs::temp_directory_path() / "pb_toolkit_examples_root";
  const fs::path example = root / "engine" / "toolkit" / "opencv" / "examples" / "ocv-01-parts-counter";
  std::error_code ec;
  fs::remove_all(root, ec);
  fs::create_directories(example, ec);
  std::ofstream(root / "commands.toml") << "";  // the engine root's marker, with engine/toolkit
  std::ofstream(example / "station.toml")
      << "[station]\nformat = 0\nname = \"ocv-01-parts-counter\"\nversion = \"0.1.0\"\n"
         "engine = \">=0.1\"\nlanguage = \"cpp\"\nrun = \"build/x\"\nport = 8781\n";
  std::ofstream(example / "descriptor.toml") << "domain = \"parts\"\n";

  setenv("PAPERBOAT_ROOT", root.c_str(), 1);

  CHECK(fs::equivalent(core::StationManager::resolve_station_dir("ocv-01"), example));
  CHECK(fs::equivalent(core::StationManager::resolve_station_dir("ocv-1"), example));
  CHECK(fs::equivalent(core::StationManager::resolve_station_dir("ocv-01-parts-counter"), example));

  const auto listed = core::StationManager::toolkit_examples();
  REQUIRE(listed.size() == 1);
  CHECK(fs::equivalent(listed[0], example));

  unsetenv("PAPERBOAT_ROOT");
  fs::remove_all(root, ec);
}

TEST_CASE("resolve_station_dir makes a relative station path absolute") {
  const fs::path rel = "pb_rel_station";
  fs::create_directories(rel);
  std::ofstream(rel / "server.py") << "\n";
  const auto dir = core::StationManager::resolve_station_dir(rel);
  CHECK(dir.is_absolute());
  CHECK(fs::equivalent(dir, rel));
  fs::remove_all(rel);
}

TEST_CASE("a Python station gets `import paperboat` on PYTHONPATH and $PAPERBOAT_PYTHON's interpreter (pb#223)") {
  const fs::path root = fs::temp_directory_path() / "pb_python_env_root";
  fs::remove_all(root);
  fs::create_directories(root);
  auto pythonpath = [](const core::StationManager::PythonEnv& env) {
    for (const auto& [k, v] : env.env)
      if (k == "PYTHONPATH") return v;
    return std::string{};
  };

  // No paperboat package here, and none next to this test binary: nothing to add.
  CHECK(core::StationManager::python_package_dir(root).empty());
  CHECK(pythonpath(core::StationManager::prepare_python_env(root)).empty());

  // A built copy (no CMakeLists.txt beside it, so nothing is built): first on PYTHONPATH.
  fs::create_directories(root / "python" / "paperboat");
  std::ofstream(root / "python" / "paperboat" / "__init__.py") << "\n";
  CHECK(core::StationManager::python_package_dir(root) == root / "python");
  const fs::path named_python = root / "python3.13";
  std::ofstream(named_python) << "\n";
  setenv("PYTHONPATH", "/elsewhere", 1);
  setenv("PAPERBOAT_PYTHON", named_python.c_str(), 1);
  const auto env = core::StationManager::prepare_python_env(root);
  CHECK(pythonpath(env) == (root / "python").string());  // the host's is dropped (#322)
  CHECK(env.python_bin == named_python.string());
  // A name that is not a file falls back to python3 instead of failing in the station.
  setenv("PAPERBOAT_PYTHON", "/opt/python3.13/bin/python3", 1);
  CHECK(core::StationManager::prepare_python_env(root).python_bin == "python3");
  unsetenv("PYTHONPATH");
  unsetenv("PAPERBOAT_PYTHON");
  CHECK(core::StationManager::prepare_python_env(root).python_bin == "python3");
  fs::remove_all(root);
}

TEST_CASE("the host's PYTHONPATH and JULIA_* never reach a station (#322)") {
  const fs::path dir = fs::temp_directory_path() / "pb_env_leak";
  fs::remove_all(dir);
  fs::create_directories(dir);
  setenv("PYTHONPATH", "/leak/py", 1);
  setenv("PYTHONHOME", "/leak/home", 1);
  setenv("JULIA_PROJECT", "/leak/project", 1);
  setenv("JULIA_DEPOT_PATH", "/leak/depot", 1);
  setenv("JULIA_LOAD_PATH", "/leak/load", 1);
  // What the station process really sees: the station's env laid over this process's.
  auto seen = [&](const std::vector<std::pair<std::string, std::string>>& env, const std::string& var) {
    auto r = core::ProcessRunner::run_sync({"/bin/sh", "-c", "printf %s \"$" + var + "\""}, dir, env);
    return r.stdout_text;
  };
  const auto py = core::StationManager::prepare_python_env(dir, dir).env;
  CHECK(seen(py, "PYTHONPATH").find("/leak") == std::string::npos);
  CHECK(seen(py, "PYTHONHOME").empty());
  const auto jl = core::StationManager::julia_env(dir);
  CHECK(seen(jl, "JULIA_PROJECT") == dir.string());
  CHECK(seen(jl, "JULIA_DEPOT_PATH") == (dir / ".julia").string());
  CHECK(seen(jl, "JULIA_LOAD_PATH") == "@:@stdlib");
  for (const char* var : {"PYTHONPATH", "PYTHONHOME", "JULIA_PROJECT", "JULIA_DEPOT_PATH", "JULIA_LOAD_PATH"})
    unsetenv(var);
  fs::remove_all(dir);
}

// What check's smoke test asks of an engine-hosted station's hello (QA of 0.4.0, R1): every toolkit's status in the
// protocol's schema, with an installed toolkit's plugin ("wasm" or "native", #426) among them.
TEST_CASE("an installed toolkit's status, with its plugin, is in the protocol's schema, as check's smoke test asks") {
  const fs::path root = fs::temp_directory_path() / "pb_toolkit_status_schema";
  std::error_code ec;
  fs::remove_all(root, ec);
  // a checkout with two optional toolkits that paperboat lists, each installed with a plugin of its own kind
  fs::create_directories(root / "engine");
  std::ofstream(root / "engine" / "CMakeLists.txt") << "";
  for (const auto& [name, lib] :
       {std::pair{"wasmtk", "wasmtk.plugin.wasm"}, std::pair{"nativetk", "libpaperboat_plugin_nativetk.so"}}) {
    const fs::path dir = root / "engine" / "toolkit" / name;
    fs::create_directories(dir / "lib");
    std::ofstream(dir / "toolkit.toml") << "name = \"" << name << "\"\noptional = true\n";
    std::ofstream(dir / "lib" / lib) << "";
  }
  std::vector<tk::ToolkitEntry> list;
  {
    const UsePaperboat listing(stand_in::paperboat(
        root / "listing",
        "[[toolkits]]\nname = \"wasmtk\"\nkind = \"optional\"\n[[toolkits]]\nname = \"nativetk\"\nkind = \"optional\"\n"));
    list = tk::list_toolkits(root, {});
  }

  const auto toolkits = nlohmann::json::parse(tk::toolkits_json(list));
  const auto plugin_of = [&](const std::string& name) {
    for (const auto& t : toolkits)
      if (t.value("name", "") == name) return t.value("plugin", "");
    return std::string("(not listed)");
  };
  CHECK(plugin_of("wasmtk") == "wasm");
  CHECK(plugin_of("nativetk") == "native");
  // the hello as the engine sends it, checked as protocol/smoke_test.py checks it
  const nlohmann::json hello = {
      {"type", "hello"}, {"protocol", "paperboat/0"}, {"engine", "test"}, {"toolkits", toolkits}};
  const fs::path protocol = tk::find_repo_root() / "protocol";
  const auto checked = core::ProcessRunner::run_sync(
      {"python3", "-I", "-c",
       "import json, sys; sys.path.insert(0, sys.argv[1]); from conformance import Validator\n"
       "schema = json.load(open(sys.argv[1] + '/schema/paperboat-0.schema.json'))\n"
       "errors = list(Validator({**schema, '$ref': '#/$defs/toUI'}).iter_errors(json.loads(sys.argv[2])))\n"
       "print('; '.join('/'.join(map(str, e.path)) + ': ' + e.message for e in errors))\n"
       "sys.exit(1 if errors else 0)",
       protocol.string(), hello.dump()});
  INFO(checked.stdout_text << checked.stderr_text);
  CHECK(checked.exit_code == 0);
  fs::remove_all(root, ec);
}

TEST_CASE("list_toolkits includes built-in toolkit and inspect_toolkit categorizes blocks and instruments") {
  const auto list = tk::list_toolkits();
  REQUIRE_FALSE(list.empty());
  CHECK(list.front().name == "builtin");
  CHECK(list.front().builtin);
  CHECK(list.front().installed);
  CHECK_FALSE(list.front().optional);

  const auto j = nlohmann::json::parse(tk::toolkits_json(list));
  REQUIRE(j.is_array());
  REQUIRE_FALSE(j.empty());
  CHECK(j[0]["name"] == "builtin");
  CHECK(j[0]["builtin"] == true);
  CHECK(j[0]["installed"] == true);
  // Every built-in package, so the block library shelves it as built in (#195).
  const auto packages = j[0].value("packages", std::vector<std::string>{});
  for (const char* package : {"base", "continuous", "discrete"})
    CHECK(std::ranges::count(packages, std::string(package)) == 1);

  // Built-in toolkit cannot be installed or uninstalled
  CHECK_FALSE(tk::install_toolkit("builtin").ok);
  CHECK_FALSE(tk::uninstall_toolkit("builtin").ok);

  // Inspecting "builtin" aggregates flow blocks and board instruments
  const auto builtin_res = tk::inspect_toolkit("builtin");
  CHECK(builtin_res.found);
  CHECK(builtin_res.name == "builtin");
  CHECK(builtin_res.builtin);
  CHECK(builtin_res.installed);
  CHECK_FALSE(builtin_res.flow_blocks.empty());
  CHECK_FALSE(builtin_res.board_instruments.empty());

  const auto builtin_json = nlohmann::json::parse(tk::toolkit_inspect_json(builtin_res));
  CHECK(builtin_json["name"] == "builtin");
  CHECK(builtin_json["builtin"] == true);
  CHECK(builtin_json["flow_blocks"].size() == builtin_res.flow_blocks.size());
  CHECK(builtin_json["board_instruments"].size() == builtin_res.board_instruments.size());

  const auto builtin_text = tk::toolkit_inspect_text(builtin_res);
  CHECK_THAT(builtin_text, ContainsSubstring("Toolkit: builtin (built-in)"));
  CHECK_THAT(builtin_text, ContainsSubstring("Flow blocks"));
  CHECK_THAT(builtin_text, ContainsSubstring("Board instruments"));

  // Inspecting individual packages ("math", "board")
  const auto math_res = tk::inspect_toolkit("math");
  CHECK(math_res.found);
  CHECK(math_res.builtin);
  CHECK_FALSE(math_res.flow_blocks.empty());
  CHECK(math_res.board_instruments.empty());

  const auto dash_res = tk::inspect_toolkit("board");
  CHECK(dash_res.found);
  CHECK(dash_res.builtin);
  CHECK_FALSE(dash_res.board_instruments.empty());

#ifdef PAPERBOAT_HAS_OPENCV
  tk::Registry reg = tk::builtins();
  tk::opencv::register_opencv(reg);
  const auto cv_res = tk::inspect_toolkit("opencv", reg);
  CHECK(cv_res.found);
  CHECK_FALSE(cv_res.builtin);
  CHECK(cv_res.installed);
  CHECK_FALSE(cv_res.station_blocks.empty());
  CHECK_FALSE(cv_res.flow_blocks.empty());
  CHECK_FALSE(cv_res.board_instruments.empty());
#endif

  // Unknown toolkit returns found = false
  const auto unknown_res = tk::inspect_toolkit("nonexistent_xyz");
  CHECK_FALSE(unknown_res.found);
}

namespace {
// A current module for `station` (station ABI 2), as `paperboat module build` leaves it: so it starts in the station
// host (PAPERBOAT_STATION) with nothing to build (paperboat#301)
void give_module(const fs::path& station) {
  if (!fs::exists(station / "main.cpp"))
    std::ofstream(station / "main.cpp") << "int main() {}\n";  // what it's built from
  const fs::path bin = fake_paperboat(station.parent_path() / (station.filename().string() + "-builder"), "build", 2);
  REQUIRE(core::ProcessRunner::run_sync({bin.string(), "module", "build", station.string()}).exit_code == 0);
}

// The CLI built with these tests: <build>/tests/paperboat_tests -> <build>/tools/simplicial-engine.
fs::path find_cli() {
  const fs::path beside = paperboat::platform::exe_path().parent_path().parent_path() / "tools" / "simplicial-engine";
  return fs::is_regular_file(beside) ? beside : fs::path{"bin/paperboat"};
}
}  // namespace

TEST_CASE("a --port that is not a port number is an error, not an uncaught exception (#191)") {
  const fs::path cli = find_cli();
  REQUIRE(fs::is_regular_file(cli));
  const std::vector<std::vector<std::string>> commands = {{"web", "start"},
                                                          {"web", "restart"},
                                                          {"web", "stop"},
                                                          {"restart", "no_such_station"},
                                                          {"open", "no_such_file.psf"}};
  for (const auto& command : commands) {
    for (const std::string port : {"x", "99999999999", "0", "70000", "-1", "80x", ""}) {
      auto args = command;
      args.insert(args.begin(), cli.string());
      args.insert(args.end(), {"--port", port});
      const auto r = core::ProcessRunner::run_sync(args);
      INFO(command[0] << " " << command.back() << " --port '" << port << "'");
      // a plain error exit: not the abort an uncaught std::invalid_argument ends in (SIGABRT, 134 or -6)
      CHECK(r.exit_code == 1);
      CHECK(r.stderr_text.find("--port takes a port number") != std::string::npos);
      CHECK(r.stderr_text.find("terminate") == std::string::npos);
    }
  }
}

TEST_CASE("paperboat open validates project file and station") {
  const fs::path cli = find_cli();
  REQUIRE(fs::is_regular_file(cli));

  // Missing file fails
  auto res1 = core::ProcessRunner::run_sync({cli.string(), "open", "nonexistent_file.psf"});
  CHECK(res1.exit_code != 0);

  // Invalid JSON fails
  const fs::path tmp = fs::temp_directory_path() / "bad_project.psf";
  std::ofstream(tmp) << "not json content";
  auto res2 = core::ProcessRunner::run_sync({cli.string(), "open", tmp.string()});
  CHECK(res2.exit_code != 0);
  fs::remove(tmp);

  // Missing station in project fails
  std::ofstream(tmp) << "{\"paperboat\": 0, \"flow\": {}}";
  auto res3 = core::ProcessRunner::run_sync({cli.string(), "open", tmp.string()});
  CHECK(res3.exit_code != 0);

  // Unknown station fails
  std::ofstream(tmp) << "{\"paperboat\": 0, \"station\": \"nonexistent_station_xyz\", \"flow\": {}}";
  auto res4 = core::ProcessRunner::run_sync({cli.string(), "open", tmp.string()});
  CHECK(res4.exit_code != 0);
  fs::remove(tmp);

  // Valid project with --run runs headlessly against a station: a built one, the program a script
  // (a Python station's process is the engine itself now, with a runtime from paperboatd).
  const fs::path station_dir = fs::temp_directory_path() / "pb_test_station";
  fs::remove_all(station_dir);
  fs::create_directories(station_dir);
  std::ofstream(station_dir / "station.toml") << "[station]\nformat = 0\nname = \"test_probe\"\nlanguage = \"cpp\"\n"
                                                 "run = \"server.sh\"\ndescriptor = \"descriptor.toml\"\n";
  std::ofstream(station_dir / "descriptor.toml") << "domain = \"test_probe\"\nimport = [\"math\"]\n";
  const auto script = [&](const std::string& body) {
    std::ofstream(station_dir / "server.sh") << "#!/bin/sh\n" << body << "\n";
    fs::permissions(station_dir / "server.sh", fs::perms::owner_all);
  };
  script("exit 0");
  // a C++ station runs in the station host from its module (paperboat#301): the script stands in for the host
  give_module(station_dir);
  ::setenv("PAPERBOAT_STATION", (station_dir / "server.sh").c_str(), 1);
  // a Paperboat that says no build image's digest (0.5.0): the module's made-up image is current
  const UsePaperboat paperboat(fake_paperboat(fs::temp_directory_path() / "pb_test_station-paperboat", "no-podman"));

  const fs::path valid_proj = fs::temp_directory_path() / "test_run.psf";
  std::ofstream(valid_proj) << "{\"paperboat\": 0, \"station\": \"" + station_dir.string() +
                                   "\", \"flow\": {\"nodes\": [], \"edges\": []}}";
  auto res5 = core::ProcessRunner::run_sync({cli.string(), "open", valid_proj.string(), "--run", "--no-build", "--port",
                                             std::to_string(core::StationManager::find_free_port(23000, 23999))});
  CHECK(res5.exit_code == 0);

  // --record is handed to the station as PAPERBOAT_RECORD (#277), for open and run alike.
  const fs::path record_dir = fs::temp_directory_path() / "pb_test_record";
  fs::remove_all(record_dir);
  script("printf %s \"$PAPERBOAT_RECORD\" > seen.txt");
  auto res6 = core::ProcessRunner::run_sync({cli.string(), "open", valid_proj.string(), "--run", "--no-build",
                                             "--record", record_dir.string(), "--port",
                                             std::to_string(core::StationManager::find_free_port(23000, 23999))});
  CHECK(res6.exit_code == 0);
  std::ifstream seen(station_dir / "seen.txt");
  std::string record_seen;
  std::getline(seen, record_seen);
  CHECK(record_seen == fs::absolute(record_dir).lexically_normal().string());
  CHECK(fs::is_directory(record_dir));

  // --results is handed to the station as PAPERBOAT_RESULTS (simplicial#465), and `run <flow.psf>` runs it headless;
  // a run that never ends can't write one
  const fs::path results = fs::temp_directory_path() / "pb_test_results" / "run.pbr";
  script("printf %s \"$PAPERBOAT_RESULTS\" > seen.txt");
  auto res7 = core::ProcessRunner::run_sync({cli.string(), "run", valid_proj.string(), "--no-build", "--results",
                                             results.string(), "--port",
                                             std::to_string(core::StationManager::find_free_port(23000, 23999))});
  CHECK(res7.exit_code == 0);
  std::ifstream seen_results(station_dir / "seen.txt");
  std::string results_seen;
  std::getline(seen_results, results_seen);
  CHECK(results_seen == fs::absolute(results).lexically_normal().string());
  // what it prints: that it started (as simplicial, not paperboat), how the run ended, the run's own warning, and where
  // the file is; not one line per sample, which the file has. Without --results every message is still printed.
  script(
      "mkdir -p \"$(dirname \"$PAPERBOAT_RESULTS\")\" && echo results > \"$PAPERBOAT_RESULTS\"\n"
      "echo '{\"type\":\"signal\",\"node\":\"graph\",\"t\":0.5,\"v\":1.25}'\n"
      "echo '{\"type\":\"log\",\"level\":\"warn\",\"text\":\"careful\"}'\n"
      "echo '{\"type\":\"run.finished\",\"run\":\"run-1\",\"status\":\"done\"}'");
  auto res9 = core::ProcessRunner::run_sync({cli.string(), "run", valid_proj.string(), "--no-build", "--results",
                                             results.string(), "--port",
                                             std::to_string(core::StationManager::find_free_port(23000, 23999))});
  INFO(res9.stdout_text << res9.stderr_text);
  CHECK(res9.exit_code == 0);
  CHECK(res9.stdout_text.find("simplicial running ") != std::string::npos);
  CHECK(res9.stdout_text.find("paperboat running") == std::string::npos);
  CHECK(res9.stdout_text.find("careful") != std::string::npos);
  CHECK(res9.stdout_text.find("\"run.finished\"") != std::string::npos);
  CHECK(res9.stdout_text.find("\"type\":\"signal\"") == std::string::npos);
  CHECK(res9.stdout_text.find("results: " + fs::absolute(results).lexically_normal().string()) != std::string::npos);
  script("echo '{\"type\":\"signal\",\"node\":\"graph\",\"t\":0.5,\"v\":1.25}'");
  const auto res10 =
      core::ProcessRunner::run_sync({cli.string(), "open", valid_proj.string(), "--run", "--no-build", "--port",
                                     std::to_string(core::StationManager::find_free_port(23000, 23999))});
  CHECK(res10.stdout_text.find("\"type\":\"signal\"") != std::string::npos);
  CHECK(res10.stdout_text.find("results: ") == std::string::npos);
  // --verbose prints every message of such a run too
  script(
      "mkdir -p \"$(dirname \"$PAPERBOAT_RESULTS\")\" && echo results > \"$PAPERBOAT_RESULTS\"\n"
      "echo '{\"type\":\"signal\",\"node\":\"graph\",\"t\":0.5,\"v\":1.25}'");
  const auto res11 = core::ProcessRunner::run_sync(
      {cli.string(), "run", valid_proj.string(), "--no-build", "--results", results.string(), "--verbose", "--port",
       std::to_string(core::StationManager::find_free_port(23000, 23999))});
  CHECK(res11.exit_code == 0);
  CHECK(res11.stdout_text.find("\"type\":\"signal\"") != std::string::npos);
  // a run that failed after writing its file still says where it is (its log and what made it are the useful part), and
  // says what went wrong on stderr; a file left by an earlier run is not this run's
  const auto port_for_run = [] { return std::to_string(core::StationManager::find_free_port(23000, 23999)); };
  fs::remove(results);
  script(
      "mkdir -p \"$(dirname \"$PAPERBOAT_RESULTS\")\" && echo results > \"$PAPERBOAT_RESULTS\"\n"
      "echo '{\"type\":\"log\",\"level\":\"error\",\"text\":\"boom\"}'\n"
      "echo '{\"type\":\"run.finished\",\"run\":\"run-1\",\"status\":\"failed\"}'\n"
      "exit 1");
  const auto res12 = core::ProcessRunner::run_sync({cli.string(), "run", valid_proj.string(), "--no-build", "--results",
                                                    results.string(), "--port", port_for_run()});
  INFO(res12.stdout_text << res12.stderr_text);
  CHECK(res12.exit_code == 1);
  CHECK(res12.stdout_text.find("results: " + fs::absolute(results).lexically_normal().string()) != std::string::npos);
  CHECK(res12.stdout_text.find("boom") == std::string::npos);
  CHECK(res12.stderr_text.find("boom") != std::string::npos);
  CHECK(res12.stdout_text.find("\"run.finished\"") != std::string::npos);
  script("exit 1");  // it wrote nothing: the file is the earlier run's
  const auto res13 = core::ProcessRunner::run_sync({cli.string(), "run", valid_proj.string(), "--no-build", "--results",
                                                    results.string(), "--port", port_for_run()});
  CHECK(res13.exit_code == 1);
  CHECK(res13.stdout_text.find("results: ") == std::string::npos);
  // a station that says why it stopped (a results file it can't write): said once, as the station said it
  script("echo 'error: no results written to somewhere' >&2\nexit 1");
  const auto res14 = core::ProcessRunner::run_sync({cli.string(), "run", valid_proj.string(), "--no-build", "--results",
                                                    results.string(), "--port", port_for_run()});
  INFO(res14.stdout_text << res14.stderr_text);
  CHECK(res14.exit_code == 1);
  const std::string said = res14.stdout_text + res14.stderr_text;
  CHECK(said.find("no results written to somewhere") != std::string::npos);
  CHECK(said.find("no results written to somewhere") == said.rfind("no results written to somewhere"));
  // a station that says why it stopped before it was up fails its start (the page says so); one that said an `error:` on
  // the way, came up, and exited non-zero later didn't fail to start (#101)
  const auto failed_start_on = [](const std::string& port) {
    for (const auto& b : core::StationManager::list_starting_stations())
      if (b.port == std::stoi(port) && b.state == "failed") return true;
    return false;
  };
  const std::string early = port_for_run();
  const auto res15 = core::ProcessRunner::run_sync(
      {cli.string(), "run", valid_proj.string(), "--no-build", "--results", results.string(), "--port", early});
  CHECK(res15.exit_code == 1);
  CHECK(failed_start_on(early));
  // the host's command line ends in --port <n>: the record it makes at that port is what a station that serves makes
  script(
      "echo 'error: stale' >&2\nport=$(echo \"$*\" | sed 's/.*--port \\([0-9]*\\).*/\\1/')\n"
      "printf '{}' > \"$PAPERBOAT_RUNTIME_DIR/station-$port.json\"\nsleep 1\n"
      "rm -f \"$PAPERBOAT_RUNTIME_DIR/station-$port.json\"\nexit 1");
  const std::string late = port_for_run();
  const auto res16 = core::ProcessRunner::run_sync(
      {cli.string(), "run", valid_proj.string(), "--no-build", "--results", results.string(), "--port", late});
  INFO(res16.stdout_text << res16.stderr_text);
  CHECK(res16.exit_code == 1);
  CHECK_FALSE(failed_start_on(late));
  auto res8 = core::ProcessRunner::run_sync({cli.string(), "open", valid_proj.string(), "--results", results.string()});
  CHECK(res8.exit_code == 2);
  CHECK(res8.stderr_text.find("--results needs a run that ends") != std::string::npos);

  ::unsetenv("PAPERBOAT_STATION");
  fs::remove(valid_proj);
  fs::remove_all(record_dir);
  fs::remove_all(station_dir);
  fs::remove_all(fs::temp_directory_path() / "pb_test_station-builder");
}

// The app saves format 1 (#66): the station is a header, found at its path from the .psf, else in the hub.
TEST_CASE("paperboat open --run finds a format-1 flow's station at its relative path, then in the hub") {
  const fs::path cli = find_cli();
  REQUIRE(fs::is_regular_file(cli));
  const fs::path hub = fs::temp_directory_path() / "pb_test_hub_66";
  fs::remove_all(hub);
  const fs::path station = hub / "stations" / "rig";
  fs::create_directories(station);
  fs::create_directories(hub / "flows");
  std::ofstream(station / "station.toml")
      << "[station]\nformat = 0\nname = \"test_rel_probe\"\nversion = \"0.1.0\"\n"
         "language = \"cpp\"\nrun = \"server.sh\"\ndescriptor = \"descriptor.toml\"\n";
  std::ofstream(station / "descriptor.toml") << "domain = \"test_rel_probe\"\nimport = [\"math\"]\n";
  std::ofstream(station / "server.sh") << "#!/bin/sh\nprintf ran > ran.txt\n";
  fs::permissions(station / "server.sh", fs::perms::owner_all);
  // a C++ station runs in the station host from its module (paperboat#301): the script stands in for the host
  give_module(station);
  ::setenv("PAPERBOAT_STATION", (station / "server.sh").c_str(), 1);
  // a Paperboat that says no build image's digest (0.5.0): the module's made-up image is current
  const UsePaperboat paperboat(fake_paperboat(hub.parent_path() / "pb_test_hub_66-paperboat", "no-podman"));

  const auto flow = [&](const std::string& path) {
    const fs::path psf = hub / "flows" / "x.psf";
    std::ofstream(psf) << nlohmann::json{{"paperboat", 1},
                                         {"station",
                                          {{"name", "test_rel_probe"}, {"version", "0.1.0"}, {"path", path}}},
                                         {"flow",
                                          {{"nodes", nlohmann::json::array()}, {"edges", nlohmann::json::array()}}}}
                              .dump();
    fs::remove(station / "ran.txt");
    return core::ProcessRunner::run_sync({cli.string(), "open", psf.string(), "--run", "--no-build", "--port",
                                          std::to_string(core::StationManager::find_free_port(23000, 23999))});
  };

  const auto at_path = flow("../stations/rig");
  INFO(at_path.stdout_text << at_path.stderr_text);
  CHECK(at_path.exit_code == 0);
  CHECK(fs::is_regular_file(station / "ran.txt"));

  // a stale path, in a folder whose .paperboat/ has no hub.toml (as ~/.paperboat/stations has): not a hub, no station
  fs::create_directories(hub / ".paperboat");
  const auto not_a_hub = flow("../stations/moved");
  CHECK(not_a_hub.exit_code != 0);

  // a stale path: the hub (the folder with a .paperboat/hub.toml) still has it
  std::ofstream(hub / ".paperboat" / "hub.toml") << "id = \"h_test\"\n";
  const auto in_hub = flow("../stations/moved");
  INFO(in_hub.stdout_text << in_hub.stderr_text);
  CHECK(in_hub.exit_code == 0);
  CHECK(fs::is_regular_file(station / "ran.txt"));

  // format 2 is not one this tool reads
  std::ofstream(hub / "flows" / "x.psf") << R"({"paperboat": 2, "station": {"name": "test_rel_probe"}, "flow": {}})";
  CHECK(core::ProcessRunner::run_sync({cli.string(), "open", (hub / "flows" / "x.psf").string(), "--run"}).exit_code !=
        0);
  ::unsetenv("PAPERBOAT_STATION");
  fs::remove_all(hub);
}

TEST_CASE("every command in the table is in the help menu and the prompt's help") {
  const fs::path cli = find_cli();
  REQUIRE(fs::is_regular_file(cli));
  const auto table =
      nlohmann::json::parse(core::ProcessRunner::run_sync({cli.string(), "commands", "--json"}).stdout_text);
  const auto help = core::ProcessRunner::run_sync({cli.string(), "--help"}).stdout_text;
  REQUIRE(table.size() > 10);
  for (const auto& c : table) {
    const std::string name = c["name"];
    INFO("command: " << name);
    CHECK(help.find("  " + name) != std::string::npos);  // a line of the manual starts with it
  }
}

TEST_CASE("the version and the usage paperboat shows name simplicial and every option of a headless run") {
  const fs::path cli = find_cli();
  REQUIRE(fs::is_regular_file(cli));
  CHECK(core::ProcessRunner::run_sync({cli.string(), "--version"}).stdout_text.starts_with("simplicial "));
  const auto table =
      nlohmann::json::parse(core::ProcessRunner::run_sync({cli.string(), "commands", "--json"}).stdout_text);
  int seen = 0;
  for (const auto& c : table)
    if (c["name"] == "run" || c["name"] == "open") {
      ++seen;
      INFO("command: " << c["name"]);
      CHECK(c.dump().find("--verbose") != std::string::npos);  // as the engine's own help lists it
    }
  CHECK(seen == 2);
}

TEST_CASE("start, stop and restart are one command each, and run no longer aliases start") {
  const fs::path cli = find_cli();
  REQUIRE(fs::is_regular_file(cli));
  const auto table =
      nlohmann::json::parse(core::ProcessRunner::run_sync({cli.string(), "commands", "--json"}).stdout_text);
  int starts = 0;
  for (const auto& c : table) {
    if (c["name"] == "start") ++starts;
    if (c["name"] == "run") CHECK(c["aliases"].empty());
  }
  CHECK(starts == 1);
}

TEST_CASE("start names what it could not find; apps are the platform's, not the engine's (#131)") {
  const fs::path cli = find_cli();
  REQUIRE(fs::is_regular_file(cli));
  const auto missing = core::ProcessRunner::run_sync({cli.string(), "start", "no-such-thing-xyz"});
  CHECK(missing.exit_code == 1);
  CHECK(missing.stderr_text.find("is not a station") != std::string::npos);
  // `paperboat app` installs apps; the engine has no app manager and ships no apps.toml
  const auto squero = core::ProcessRunner::run_sync({cli.string(), "squero", "list"});
  CHECK(squero.exit_code != 0);
  CHECK(squero.stderr_text.find("unknown command") != std::string::npos);
  CHECK_FALSE(fs::exists(fs::path(PAPERBOAT_TEST_DATA) / ".." / ".." / ".." / "apps.toml"));
}

TEST_CASE("list --json says what kind each running thing is") {
  const fs::path cli = find_cli();
  REQUIRE(fs::is_regular_file(cli));
  const auto rows = nlohmann::json::parse(core::ProcessRunner::run_sync({cli.string(), "list", "--json"}).stdout_text);
  REQUIRE(rows.is_array());
  for (const auto& r : rows) {
    CHECK((r["kind"] == "station" || r["kind"] == "paperboat"));
    CHECK(r.contains("port"));
    CHECK(r.contains("pid"));
  }
}

TEST_CASE("paperboat status: a start's stage, its failure, and stale records pruned (pb#332)") {
  using paperboat::core::StationManager;
  using paperboat::core::StartingStation;
  const auto status = [](std::string_view filter = {}) {
    return nlohmann::json::parse(StationManager::status_json(filter))["stations"];
  };
  const auto clear = [](int pid) { StationManager::remove_start_record(pid); };

  // Building, from this (live) process: shown with its stage.
  StartingStation me{.name = "pb332-demo",
                     .dir = "/tmp/pb332-demo",
                     .port = 59331,
                     .pid = static_cast<int>(getpid()),
                     .state = "building",
                     .stage = "compile",
                     .started_at_ms = 0,
                     .updated_at_ms = 0,
                     .error = {}};
  StationManager::write_start_record(me);
  auto mine = status("pb332-demo");
  REQUIRE(mine.size() == 1);
  CHECK(mine[0]["state"] == "building");
  CHECK(mine[0]["stage"] == "compile");
  CHECK(status("59331").size() == 1);  // by port too
  CHECK(status("someone-else").empty());

  // A start whose process is gone, still building: pruned.
  const pid_t child = fork();
  if (child == 0) _exit(0);
  waitpid(child, nullptr, 0);
  StartingStation dead = me;
  dead.name = "pb332-dead";
  dead.port = 59332;
  dead.pid = static_cast<int>(child);
  StationManager::write_start_record(dead);
  CHECK(status("pb332-dead").empty());
  CHECK_FALSE(std::filesystem::exists(StationManager::start_record_path(dead.pid)));

  // Failed, its process gone: kept (a minute) with its error for a wait screen.
  dead.state = "failed";
  dead.error = "build failed: main.cpp:18:1: error: expected unqualified-id";
  StationManager::write_start_record(dead);
  auto failed = status("pb332-dead");
  REQUIRE(failed.size() == 1);
  CHECK(failed[0]["state"] == "failed");
  CHECK(failed[0]["error"] == dead.error);

  // A later start on the same port replaces the failure.
  std::this_thread::sleep_for(std::chrono::milliseconds(5));
  me.port = dead.port;
  me.started_at_ms = 0;  // a new start
  StationManager::write_start_record(me);
  auto now = status("59332");
  REQUIRE(now.size() == 1);
  CHECK(now[0]["state"] == "building");

  clear(me.pid);
  clear(dead.pid);
  CHECK(status("pb332-demo").empty());

  // Failed two minutes ago for toolkits it needs (#122): kept for the wait screen's Install, unlike a plain failure;
  // a new start on its port replaces it.
  const auto old_record = [](int pid, int port, const nlohmann::json& missing) {
    const int64_t then =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch())
            .count() -
        120'000;
    nlohmann::json doc = {{"name", "pb122"},
                          {"dir", "/tmp/pb122"},
                          {"port", port},
                          {"pid", pid},
                          {"state", "failed"},
                          {"stage", "prepare"},
                          {"started_at_ms", then},
                          {"updated_at_ms", then},
                          {"error", "needs the control toolkit"}};
    if (!missing.empty()) doc["missing"] = missing;
    std::ofstream(StationManager::start_record_path(pid)) << doc.dump() << '\n';
  };
  old_record(999921, 59333, nlohmann::json::array({"control"}));
  old_record(999922, 59334, nlohmann::json::array());
  const auto kept = status("59333");
  REQUIRE(kept.size() == 1);
  CHECK(kept[0]["missing"] == nlohmann::json::array({"control"}));
  CHECK(status("59334").empty());  // a plain failure: gone after a minute
  StartingStation again{.name = "pb122",
                        .dir = "/tmp/pb122",
                        .port = 59333,
                        .pid = static_cast<int>(getpid()),
                        .state = "building",
                        .stage = "prepare",
                        .started_at_ms = 0,
                        .updated_at_ms = 0,
                        .error = {}};
  StationManager::write_start_record(again);
  CHECK_FALSE(std::filesystem::exists(StationManager::start_record_path(999921)));
  auto now_at = status("59333");
  REQUIRE(now_at.size() == 1);
  CHECK(now_at[0]["state"] == "building");
  clear(again.pid);
}

TEST_CASE("Installed package discovers sibling scratchpad binary when engine/scratchpad is absent") {
  const fs::path cli = find_cli();
  REQUIRE(fs::is_regular_file(cli));

  // Checkout root (where tests run): resolves source engine/scratchpad and built binary.
  const fs::path repo_root = cli.parent_path().parent_path().parent_path().parent_path();
  if (fs::is_directory(repo_root / "engine" / "scratchpad")) {
    CHECK(core::StationManager::resolve_station_dir("scratchpad") == repo_root / "engine" / "scratchpad");
    const fs::path built_wb = core::StationManager::scratchpad_binary(repo_root);
    if (!built_wb.empty()) CHECK(fs::is_regular_file(built_wb));
  }

  // Simulated installed prefix (<tmp>/bin/paperboat + sibling paperboat-scratchpad, <tmp>/share/paperboat, no checkout).
  const fs::path prefix = fs::temp_directory_path() / ("pb_wb_install_" + std::to_string(getpid()));
  std::error_code ec;
  fs::remove_all(prefix, ec);
  const fs::path bin_dir = prefix / "bin";
  const fs::path share_dir = prefix / "share" / "paperboat";
  fs::create_directories(bin_dir);
  fs::create_directories(share_dir);
  fs::create_directories(share_dir / "protocol");  // an installed engine's marker
  const fs::path installed_cli = bin_dir / "paperboat";
  fs::copy_file(cli, installed_cli, fs::copy_options::overwrite_existing);

  // Without sibling paperboat-scratchpad, scratchpad is not listed.
  const auto without_wb = core::ProcessRunner::run_sync({installed_cli.string(), "stations", "--json"}, prefix,
                                                        {{"HOME", prefix.string()}});
  REQUIRE(without_wb.ok());
  const auto rows_before = nlohmann::json::parse(without_wb.stdout_text);
  const bool has_before = std::any_of(rows_before.begin(), rows_before.end(),
                                      [](const auto& r) { return r.value("name", "") == "scratchpad"; });
  CHECK_FALSE(has_before);

  // With sibling executable paperboat-scratchpad, stations --json exposes it as builtin prebuilt scratchpad.
  const fs::path installed_wb = bin_dir / "paperboat-scratchpad";
  {
    std::ofstream out(installed_wb);
    out << "#!/bin/sh\nexit 0\n";
  }
  fs::permissions(installed_wb, fs::perms::owner_exec | fs::perms::owner_read | fs::perms::owner_write,
                  fs::perm_options::replace);

  const auto with_wb = core::ProcessRunner::run_sync({installed_cli.string(), "stations", "--json"}, prefix,
                                                     {{"HOME", prefix.string()}});
  REQUIRE(with_wb.ok());
  const auto rows_after = nlohmann::json::parse(with_wb.stdout_text);
  auto it = std::find_if(rows_after.begin(), rows_after.end(),
                         [](const auto& r) { return r.value("name", "") == "scratchpad"; });
  REQUIRE(it != rows_after.end());
  CHECK((*it)["source"] == "builtin");
  CHECK((*it)["port"] == 51301);
  CHECK((*it)["dir"] == fs::weakly_canonical(installed_wb).string());

  fs::remove_all(prefix, ec);
}

TEST_CASE("a detached run's log is its own: never written through a planted link, nor readable by others (#176)") {
  const fs::path dir = fs::temp_directory_path() / ("pb_log_test_" + std::to_string(getpid()));
  fs::remove_all(dir);
  fs::create_directories(dir);
  {
    std::ofstream(dir / "victim") << "keep";
  }
  fs::create_symlink(dir / "victim", dir / "planted.log");
  int pid = core::ProcessRunner::run_detached({"sh", "-c", "echo written"}, dir, {}, dir / "planted.log");
  REQUIRE(pid > 0);
  for (int i = 0; i < 100 && core::ProcessRunner::is_alive(pid); ++i)
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  std::this_thread::sleep_for(std::chrono::milliseconds(100));
  {
    std::ifstream in(dir / "victim");
    CHECK(std::string(std::istreambuf_iterator<char>(in), {}) == "keep");
  }
  pid = core::ProcessRunner::run_detached({"sh", "-c", "echo written"}, dir, {}, dir / "own.log");
  REQUIRE(pid > 0);
  for (int i = 0; i < 100 && !fs::exists(dir / "own.log"); ++i)
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  CHECK((fs::status(dir / "own.log").permissions() & (fs::perms::group_all | fs::perms::others_all)) ==
        fs::perms::none);
  fs::remove_all(dir);
}

TEST_CASE("without a session runtime dir, the one in the temp dir is used only when it is ours (#176)") {
  const auto saved = [](const char* name) {
    const char* v = std::getenv(name);
    return v ? std::optional<std::string>(v) : std::nullopt;
  };
  const auto own = saved("PAPERBOAT_RUNTIME_DIR"), xdg = saved("XDG_RUNTIME_DIR"), tmpdir = saved("TMPDIR");
  const fs::path tmp = fs::temp_directory_path() / ("pb_rt_test_" + std::to_string(getpid()));
  fs::remove_all(tmp);
  fs::create_directories(tmp / "elsewhere");
  ::unsetenv("PAPERBOAT_RUNTIME_DIR");
  ::unsetenv("XDG_RUNTIME_DIR");
  ::setenv("TMPDIR", tmp.c_str(), 1);
  const fs::path shared = tmp / ("paperboat-" + std::to_string(getuid()));

  // none yet: made, ours alone
  CHECK(paperboat::platform::runtime_dir() == shared);
  CHECK((fs::status(shared).permissions() & fs::perms::all) == fs::perms::owner_all);
  // one an older version made under the umask: tightened
  fs::permissions(shared, fs::perms::owner_all | fs::perms::group_read | fs::perms::group_exec |
                              fs::perms::others_read | fs::perms::others_exec);
  CHECK(paperboat::platform::runtime_dir() == shared);
  CHECK((fs::status(shared).permissions() & fs::perms::all) == fs::perms::owner_all);
  // a link planted in its place: not used
  fs::remove(shared);
  fs::create_directory_symlink(tmp / "elsewhere", shared);
  CHECK(paperboat::platform::runtime_dir() != shared);
  CHECK_FALSE(paperboat::platform::runtime_dir().string().starts_with(tmp.string()));

  const auto restore = [](const char* name, const std::optional<std::string>& v) {
    v ? ::setenv(name, v->c_str(), 1) : ::unsetenv(name);
  };
  restore("PAPERBOAT_RUNTIME_DIR", own);
  restore("XDG_RUNTIME_DIR", xdg);
  restore("TMPDIR", tmpdir);
  fs::remove_all(tmp);
}

TEST_CASE("free_port stops only what a record of ours names, never another program on the port (#177)") {
  const int port = 22900 + static_cast<int>(std::chrono::steady_clock::now().time_since_epoch().count() % 90);
  const std::string listen =
      "import socket,time\ns=socket.socket()\ns.setsockopt(socket.SOL_SOCKET,socket.SO_REUSEADDR,1)\n"
      "s.bind(('127.0.0.1'," +
      std::to_string(port) + "))\ns.listen()\ntime.sleep(60)\n";
  const int other = core::ProcessRunner::run_detached({"python3", "-c", listen}, {}, {}, {});
  REQUIRE(other > 0);
  for (int i = 0; i < 100 && !core::StationManager::is_port_listening(port); ++i)
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
  REQUIRE(core::StationManager::is_port_listening(port));

  // another app's server: left alone
  CHECK_FALSE(core::StationManager::free_port(port, 500));
  CHECK(core::ProcessRunner::is_alive(other));
  CHECK(core::StationManager::is_port_listening(port));

  // a record of ours names it: stopped
  core::RunningStation ours;
  ours.port = port;
  ours.pid = other;
  core::StationManager::register_running_station(ours);
  CHECK(core::StationManager::free_port(port, 2000));
  CHECK_FALSE(core::StationManager::is_port_listening(port));
  core::StationManager::unregister_running_station(port);
  core::ProcessRunner::kill_pid(other, SIGKILL, 200);
}

TEST_CASE("a paperboat user unit is stopped only when it runs a process of ours, never by name alone") {
  // a stand-in systemctl, first on PATH: it logs each call, and says a unit's main process is the one in `mainpid`
  // (the owner's real systemd is never asked, nor reachable from the sandbox: its own XDG_RUNTIME_DIR, no session bus)
  const fs::path tmp = fs::temp_directory_path() / ("pb-units-" + std::to_string(::getpid()));
  fs::create_directories(tmp);
  const fs::path log = tmp / "calls", mainpid = tmp / "mainpid";
  {
    std::ofstream(tmp / "systemctl") << "#!/bin/sh\necho \"$*\" >> '" << log.string() << "'\n"
                                     << "[ \"$2\" = show ] && cat '" << mainpid.string() << "'\nexit 0\n";
  }
  fs::permissions(tmp / "systemctl", fs::perms::owner_all);
  const std::string path = std::getenv("PATH") ? std::getenv("PATH") : "";
  ::setenv("PATH", (tmp.string() + ":" + path).c_str(), 1);
  const auto calls = [&] {
    std::ifstream in(log);
    std::string text((std::istreambuf_iterator<char>(in)), {});
    fs::remove(log);
    return text;
  };
  const auto main_is = [&](int pid) { std::ofstream(mainpid) << pid << "\n"; };

  // no record of ours: nothing asked, nothing stopped
  CHECK_FALSE(core::StationManager::stop_user_service("paperboat-web.service", 0));
  CHECK(calls().empty());
  // a unit of that name running someone else's process (the owner's session): asked, left alone
  main_is(1);
  CHECK_FALSE(core::StationManager::stop_user_service("paperboat-web.service", ::getpid()));
  CHECK_THAT(calls(), !ContainsSubstring("stop"));
  // its main process is ours: stopped
  main_is(::getpid());
  CHECK(core::StationManager::stop_user_service("paperboat-web.service", ::getpid()));
  CHECK_THAT(calls(), ContainsSubstring("--user stop paperboat-web.service"));

  // free_port on a port a record of ours names, whose paperboat-station-<port> unit is another's: the process goes,
  // the unit is never stopped
  const int port = 22900 + static_cast<int>(std::chrono::steady_clock::now().time_since_epoch().count() % 90);
  const std::string listen =
      "import socket,time\ns=socket.socket()\ns.setsockopt(socket.SOL_SOCKET,socket.SO_REUSEADDR,1)\n"
      "s.bind(('127.0.0.1'," +
      std::to_string(port) + "))\ns.listen()\ntime.sleep(60)\n";
  const int ours = core::ProcessRunner::run_detached({"python3", "-c", listen}, {}, {}, {});
  REQUIRE(ours > 0);
  for (int i = 0; i < 100 && !core::StationManager::is_port_listening(port); ++i)
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
  core::RunningStation record;
  record.port = port;
  record.pid = ours;
  core::StationManager::register_running_station(record);
  main_is(1);
  CHECK(core::StationManager::free_port(port, 2000));
  const std::string made = calls();
  CHECK_THAT(made, ContainsSubstring("show --property=MainPID --value paperboat-station-" + std::to_string(port) +
                                     ".service"));
  CHECK_THAT(made, !ContainsSubstring("stop"));
  core::StationManager::unregister_running_station(port);
  core::ProcessRunner::kill_pid(ours, SIGKILL, 200);

  ::setenv("PATH", path.c_str(), 1);
  fs::remove_all(tmp);
}

TEST_CASE(
    "a record's PID reused by another process isn't ours; stop and web stop say so and fail when the port stays held") {
  const fs::path cli = find_cli();
  REQUIRE(fs::is_regular_file(cli));
  const int port = 22900 + static_cast<int>(std::chrono::steady_clock::now().time_since_epoch().count() % 90);
  const std::string listen =
      "import socket,time\ns=socket.socket()\ns.setsockopt(socket.SOL_SOCKET,socket.SO_REUSEADDR,1)\n"
      "s.bind(('127.0.0.1'," +
      std::to_string(port) + "))\ns.listen()\ntime.sleep(60)\n";
  const int other = core::ProcessRunner::run_detached({"python3", "-c", listen}, {}, {}, {});
  REQUIRE(other > 0);
  for (int i = 0; i < 100 && !core::StationManager::is_port_listening(port); ++i)
    std::this_thread::sleep_for(std::chrono::milliseconds(50));

  // a record of ours names that PID, but from a process that started at another time: ours died, the PID was reused
  core::RunningStation record;
  record.port = port;
  record.pid = other;
  core::StationManager::register_running_station(record);
  const fs::path file = core::StationManager::runtime_record_path(port);
  auto doc = nlohmann::json::parse(std::ifstream(file));
  REQUIRE(doc.contains("pid_start"));
  doc["pid_start"] = doc["pid_start"].get<long long>() + 1;
  std::ofstream(file) << doc.dump();

  CHECK_FALSE(core::StationManager::free_port(port, 500));
  const auto web = core::ProcessRunner::run_sync({cli.string(), "web", "stop", "--port", std::to_string(port)});
  CHECK(web.exit_code != 0);
  CHECK_THAT(web.stderr_text, ContainsSubstring("held by another program"));
  CHECK_THAT(web.stdout_text, !ContainsSubstring("stopped"));
  const auto stop = core::ProcessRunner::run_sync({cli.string(), "stop", std::to_string(port)});
  CHECK(stop.exit_code != 0);
  CHECK_THAT(stop.stderr_text, ContainsSubstring("held by another program"));
  CHECK(core::ProcessRunner::is_alive(other));
  CHECK(core::StationManager::is_port_listening(port));

  core::StationManager::unregister_running_station(port);
  core::ProcessRunner::kill_pid(other, SIGKILL, 200);
}

TEST_CASE(
    "toolkit list as a command: paperboat's answer when it gives one; a hung paperboat holds it 10 s at most and never holds exit (pb#256)") {
  const fs::path cli = find_cli();
  REQUIRE(fs::is_regular_file(cli));
  const fs::path tmp = fs::temp_directory_path() / "pb_cli_toolkit_list_paperboat";
  fs::remove_all(tmp);
  fs::create_directories(tmp);
  const auto fake = [&](const std::string& name, const std::string& body) {
    const fs::path f = tmp / name;
    std::ofstream(f) << "#!/bin/sh\n[ \"$1 $2 $3\" = \"toolkit list --json\" ] || exit 2\n" << body << "\n";
    fs::permissions(f, fs::perms::owner_all, fs::perm_options::replace);
    return f.string();
  };
  const auto run = [&](const std::string& pb, std::vector<std::string> args) {
    args.insert(args.begin(), cli.string());
    return core::ProcessRunner::run_sync(args, {}, {{"PAPERBOAT_BIN", pb}}, std::chrono::seconds(60));
  };
  // a working paperboat: its list, at once
  auto t0 = std::chrono::steady_clock::now();
  auto r = run(
      fake(
          "works",
          R"(echo '[{"name":"fromcli","kind":"optional","repo":"r","commits":{"v1.0.0":"1111111111111111111111111111111111111111"}}]')"),
      {"toolkit", "list", "--json"});
  INFO(r.stderr_text);
  CHECK(r.exit_code == 0);
  CHECK_THAT(r.stdout_text, ContainsSubstring("\"fromcli\""));
  CHECK(std::chrono::steady_clock::now() - t0 < std::chrono::seconds(5));
  // a hung one: the list answers by 10 s (the built-in toolkit alone) and the process ends then, not when paperboat would; its
  // child, whose pid it writes down, ends with it (its process group). Only that pid is looked at: another program's
  // `sleep 90` on this machine is none of this test's business (#331).
  const fs::path sleeper = tmp / "sleep.pid";
  for (const auto& args : {std::vector<std::string>{"toolkit", "list", "--json"},
                           std::vector<std::string>{"toolkit", "install", "no-such-kit"}}) {
    t0 = std::chrono::steady_clock::now();
    r = run(fake("hangs", "sleep 90 & echo $! > " + sleeper.string() + "\nwait\necho '[]'"), args);
    const auto took = std::chrono::steady_clock::now() - t0;
    INFO(args[1] << ": " << std::chrono::duration_cast<std::chrono::seconds>(took).count() << " s; " << r.stderr_text);
    CHECK(took < std::chrono::seconds(13));
    CHECK_THAT(r.stderr_text, ContainsSubstring("didn't answer in 10 s"));
    int child = 0;
    std::ifstream(sleeper) >> child;
    REQUIRE(child > 0);
    bool gone = false;
    for (int i = 0; i < 20 && !gone; ++i, std::this_thread::sleep_for(std::chrono::milliseconds(100)))
      gone = ::kill(child, 0) != 0;
    CHECK(gone);  // killed with its process group
    fs::remove(sleeper);
  }
  fs::remove_all(tmp);
}

TEST_CASE("toolkit list ended by SIGTERM or SIGINT while it asks paperboat: paperboat ends with it (pb#256)") {
  const fs::path cli = find_cli();
  REQUIRE(fs::is_regular_file(cli));
  const fs::path tmp = fs::temp_directory_path() / "pb_cli_toolkit_list_signal";
  fs::remove_all(tmp);
  fs::create_directories(tmp);
  const fs::path fake = tmp / "hangs";
  const fs::path sleeper = tmp / "sleep.pid";  // its child's pid: that one must end too (a process group, not just sh)
  std::ofstream(fake) << "#!/bin/sh\nsleep 93 & echo $! > " << sleeper.string() << "\nwait\necho '[]'\n";
  fs::permissions(fake, fs::perms::owner_all, fs::perm_options::replace);
  // python starts it (SIGINT not ignored, as a shell's background job would have it), signals it while it waits
  const std::string drive =
      "import os,signal,subprocess,sys,time\n"
      "p=subprocess.Popen([sys.argv[1],'toolkit','list','--json'],stdout=subprocess.DEVNULL,stderr=subprocess.DEVNULL)\n"
      "time.sleep(1.5)\np.send_signal(getattr(signal,sys.argv[2]))\n"
      "t=time.time()\nr=p.wait(timeout=5)\nprint(r, round(time.time()-t,1))\n";
  for (const char* sig : {"SIGTERM", "SIGINT"}) {
    const auto r = core::ProcessRunner::run_sync({"python3", "-c", drive, cli.string(), sig}, {},
                                                 {{"PAPERBOAT_BIN", fake.string()}}, std::chrono::seconds(30));
    INFO(sig << ": " << r.stdout_text << r.stderr_text);
    CHECK(r.exit_code == 0);  // it ended within 5 s of the signal
    CHECK_THAT(r.stdout_text,
               ContainsSubstring(std::string("-") + (std::string(sig) == "SIGTERM" ? "15" : "2")));  // by that signal
    int child = 0;
    std::ifstream(sleeper) >> child;
    REQUIRE(child > 0);
    bool gone = false;
    for (int i = 0; i < 20 && !gone; ++i, std::this_thread::sleep_for(std::chrono::milliseconds(100)))
      gone = ::kill(child, 0) != 0;
    CHECK(gone);
    fs::remove(sleeper);
  }
  // started with SIGINT ignored (a shell's background job): it stays ignored; the ask ends at its 10 s as ever
  const std::string ignoring =
      "import signal,subprocess,sys,time\n"
      "p=subprocess.Popen([sys.argv[1],'toolkit','list','--json'],stdout=subprocess.DEVNULL,stderr=subprocess.DEVNULL,"
      "preexec_fn=lambda: signal.signal(signal.SIGINT, signal.SIG_IGN))\n"
      "t=time.time()\ntime.sleep(1.5)\np.send_signal(signal.SIGINT)\nprint(p.wait(timeout=20), int(time.time()-t))\n";
  const auto r = core::ProcessRunner::run_sync({"python3", "-c", ignoring, cli.string()}, {},
                                               {{"PAPERBOAT_BIN", fake.string()}}, std::chrono::seconds(40));
  INFO(r.stdout_text << r.stderr_text);
  // not ended by it, nor was paperboat: it listed (the built-in toolkit alone) once paperboat's 10 s were up
  int code = -1, took = 0;
  std::istringstream(r.stdout_text) >> code >> took;
  CHECK(code == 0);
  CHECK(took >= 9);
  int child = 0;
  std::ifstream(sleeper) >> child;
  REQUIRE(child > 0);
  bool gone = false;
  for (int i = 0; i < 20 && !gone; ++i, std::this_thread::sleep_for(std::chrono::milliseconds(100)))
    gone = ::kill(child, 0) != 0;
  CHECK(gone);
  fs::remove_all(tmp);
}

TEST_CASE(
    "library install, list and uninstall: a package's subsystems, as paperboat package install runs them (paperboat#259)") {
  const fs::path cli = find_cli();
  REQUIRE(fs::is_regular_file(cli));
  const fs::path tmp = fs::temp_directory_path() / "pb_cli_library";
  fs::remove_all(tmp);
  fs::create_directories(tmp / "mytools" / "subsystem-library");
  std::ofstream(tmp / "mytools" / "subsystem-library" / "tank.pss")
      << R"({"paperboat": 1, "kind": "subsystem", "name": "tank", "flow": {"nodes": [], "edges": []}})";
  const auto run = [&](std::vector<std::string> args) {
    args.insert(args.begin(), cli.string());
    return core::ProcessRunner::run_sync(args, {}, {{"PAPERBOAT_HOME", (tmp / "home").string()}},
                                         std::chrono::seconds(30));
  };
  auto r = run({"library", "install", "mytools", "--path", (tmp / "mytools" / "subsystem-library").string()});
  INFO(r.stderr_text);
  CHECK(r.exit_code == 0);
  CHECK(r.stdout_text == "installed mytools: 1 subsystem on the library shelf (mytools/…)\n");
  CHECK(fs::is_regular_file(tmp / "home" / "subsystems" / "mytools" / "tank.pss"));
  r = run({"library", "list", "--json"});
  CHECK(nlohmann::json::parse(r.stdout_text) ==
        nlohmann::json::parse(R"([{"name": "mytools", "installed": true, "files": ["tank.pss"]}])"));
  CHECK(run({"library", "list"}).stdout_text == "mytools/tank\n");
  r = run({"library", "install", "mytools", "--path", (tmp / "nowhere").string()});
  CHECK(r.exit_code == 1);
  CHECK_THAT(r.stderr_text, ContainsSubstring("simplicial library: no folder"));
  CHECK(run({"library", "uninstall", "mytools"}).exit_code == 0);
  CHECK(run({"library", "list", "--json"}).stdout_text == "[]\n");
  CHECK(run({"library", "uninstall", "mytools"}).exit_code == 1);
  fs::remove_all(tmp);
}
