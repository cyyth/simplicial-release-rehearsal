// What the files of StationManager (engine/core/include/paperboat/core/station_manager.hpp) share: the headers, the
// socket calls of POSIX and Winsock, and the helpers more than one subject uses. Internal to engine/core.

#pragma once

#include "paperboat/core/station_manager.hpp"

#ifndef PAPERBOAT_VERSION
#define PAPERBOAT_VERSION "0.0.0-dev"
#endif

#include <algorithm>
#include <cmath>
#include <functional>
#include <array>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <cctype>
#include <fstream>
#include <iterator>
#include <optional>
#include <iostream>
#include <sstream>
#include <thread>
#include <tuple>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <windows.h>
#else
#include <dirent.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <unistd.h>
#endif
#ifdef __APPLE__
#include <arpa/inet.h>  // ntohs
#include <libproc.h>    // proc_listpids, proc_pidfdinfo, proc_pidinfo
#endif

#include <nlohmann/json.hpp>
#include <toml++/toml.hpp>

#include "paperboat/core/examples.hpp"
#include "paperboat/core/server.hpp"
#include "paperboat/core/process.hpp"
#include "paperboat/core/run.hpp"
#include "paperboat/toolkit/descriptor.hpp"
#include "paperboat/toolkit/installer.hpp"
#include "paperboat/toolkit/platform.hpp"
#include "paperboat/toolkit/solve.hpp"

namespace paperboat::core::station_manager_detail {

// Sockets, the same calls on POSIX and Winsock.
#ifdef _WIN32
using sock_t = SOCKET;
using sock_len = int;
constexpr sock_t kNoSock = INVALID_SOCKET;
inline void net_init() {
  static const bool once = [] {
    WSADATA data;
    return WSAStartup(MAKEWORD(2, 2), &data) == 0;
  }();
  (void)once;
}
inline void close_sock(sock_t s) { closesocket(s); }
inline void set_nonblocking(sock_t s) {
  u_long on = 1;
  ioctlsocket(s, FIONBIO, &on);
}
inline bool connect_pending() { return WSAGetLastError() == WSAEWOULDBLOCK; }
#else
using sock_t = int;
using sock_len = socklen_t;
constexpr sock_t kNoSock = -1;
inline void net_init() {}
inline void close_sock(sock_t s) { close(s); }
inline void set_nonblocking(sock_t s) { fcntl(s, F_SETFL, O_NONBLOCK); }
inline bool connect_pending() { return errno == EINPROGRESS; }
#endif

using nlohmann::json;
namespace fs = std::filesystem;

// Optional packages compiled into this binary (opencv, optimization). core cannot link them
// (they are optional), so the CLI installs this hook before check_station.
inline std::function<void(toolkit::Registry&)>& registry_extension() {
  static std::function<void(toolkit::Registry&)> extension;
  return extension;
}

// station.toml's [run] for the station process (core main reads PAPERBOAT_RUN).
inline std::vector<std::pair<std::string, std::string>> run_env(const StationManifest& m,
                                                                const StationRunOptions& opts) {
  std::vector<std::pair<std::string, std::string>> env;
  if (!m.run_settings.empty()) env.emplace_back("PAPERBOAT_RUN", m.run_settings);
  if (!opts.record.empty()) {
    std::error_code ec;
    const auto dir = std::filesystem::absolute(opts.record, ec).lexically_normal();
    env.emplace_back("PAPERBOAT_RECORD", (ec ? std::filesystem::path(opts.record) : dir).string());
    env.emplace_back("PAPERBOAT_VERSION", PAPERBOAT_VERSION);
    if (!opts.command.empty()) env.emplace_back("PAPERBOAT_COMMAND", opts.command);
    if (!m.version.empty()) env.emplace_back("PAPERBOAT_STATION_VERSION", m.version);
  }
  if (!opts.results.empty()) {  // the headless run's results file (results.hpp), and Paperboat's version for it
    std::error_code ec;
    const auto file = std::filesystem::absolute(opts.results, ec).lexically_normal();
    env.emplace_back("PAPERBOAT_RESULTS", (ec ? std::filesystem::path(opts.results) : file).string());
    if (const std::string version = StationManager::paperboat_version(); !version.empty())
      env.emplace_back("PAPERBOAT_PLATFORM_VERSION", version);
  }
  return env;
}

// A Julia or Python station's process: this engine's `host <dir>` (remote.cpp), before its options.
inline std::vector<std::string> remote_command(const fs::path& dir) {
  return {platform::exe_path().string(), "host", fs::absolute(dir).string()};
}

// Julia is isolated per station: its own depot, project and load path (#322).
inline std::vector<std::pair<std::string, std::string>> isolated_julia_env(const fs::path& dir) {
  std::vector<std::pair<std::string, std::string>> env;
  env.emplace_back("JULIA_PROJECT", dir.string());
  env.emplace_back("JULIA_DEPOT_PATH", (dir / ".julia").string());
  env.emplace_back("JULIA_LOAD_PATH", "@:@stdlib");
  env.emplace_back("JULIA_NUM_THREADS", "1");
  return env;
}

using toolkit::sdk_dir;

inline int64_t current_timestamp() {
  return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

inline double seconds_since(std::chrono::steady_clock::time_point start) {
  return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
}

inline std::string ws_url(int port) { return "ws://localhost:" + std::to_string(port); }

// A record's address only on this machine: ws://(127.0.0.1|[::1]|localhost):<port>, then the end or a
// path (Julix's LOCAL). Anchored there, so no userinfo gets by (ws://127.0.0.1:1@evil.example/ is evil's).
inline bool local_ws(std::string_view url) {
  for (const std::string_view host : {"ws://127.0.0.1:", "ws://[::1]:", "ws://localhost:"}) {
    if (!url.starts_with(host)) continue;
    std::size_t at = host.size();
    while (at < url.size() && std::isdigit(static_cast<unsigned char>(url[at]))) ++at;
    return at > host.size() && (at == url.size() || url[at] == '/');
  }
  return false;
}

inline void add_unique(std::vector<std::string>& list, const std::string& item) {
  if (std::ranges::find(list, item) == list.end()) list.push_back(item);
}

// The executable a C++ station's build made: the first `paperboat-*` file in `build_dir`
// that isn't an object or an archive. A multi-config generator (Visual Studio) puts it a folder
// down, per configuration; on Windows only the .exe counts (next to it are .pdb, .ilk, ...).
inline fs::path built_binary(const fs::path& build_dir) {
  std::error_code ec;
  for (const fs::path& dir : {build_dir, build_dir / "Release", build_dir / "RelWithDebInfo", build_dir / "MinSizeRel",
                              build_dir / "Debug"}) {
    for (const auto& entry : fs::directory_iterator(dir, ec)) {
      if (!entry.is_regular_file()) continue;
      const auto name = entry.path().filename().string();
      if (!name.starts_with("paperboat-")) continue;
#ifdef _WIN32
      if (entry.path().extension() == ".exe") return entry.path();
#else
      if (!name.ends_with(".o") && !name.ends_with(".a")) return entry.path();
#endif
    }
  }
  return {};
}

#ifdef _WIN32
inline bool is_junction(const fs::path& p) {
  std::error_code ec;
  return fs::symlink_status(p, ec).type() == fs::file_type::junction;
}

// Where cmake builds a station on Windows. Its tools stop at 260 characters (MSBuild's file
// tracker, the linker), and a station in a checkout builds the engine's dependencies under
// <station>/build/_deps/sundials-build/src/... (a toolkit's example sits five folders deep in the
// engine already). So when <station>/build would be long, the build lives in
// %LOCALAPPDATA%\paperboat\b\<hash>, and <station>/build is a junction to it: everything that
// looks in <station>/build still finds it. A junction needs no administrator rights.
inline fs::path cmake_build_dir(const fs::path& station_dir, const fs::path& build_dir) {
  std::error_code ec;
  if (is_junction(build_dir)) {
    const fs::path target = fs::canonical(build_dir, ec);
    return ec ? build_dir : target;
  }
  if (fs::exists(build_dir, ec) || build_dir.string().size() < 80) return build_dir;
  const char* local = std::getenv("LOCALAPPDATA");
  if (!local || !*local) return build_dir;
  char name[17];
  std::snprintf(name, sizeof name, "%016zx", std::hash<std::string>{}(fs::weakly_canonical(station_dir, ec).string()));
  const fs::path target = fs::path(local) / "paperboat" / "b" / std::string(name, 10);
  fs::create_directories(target, ec);
  if (ec) return build_dir;
  const auto link = ProcessRunner::run_sync({"cmd", "/c", "mklink", "/J", build_dir.string(), target.string()});
  return link.ok() && is_junction(build_dir) ? target : build_dir;
}
#endif

// `name.pkk` is a common typo for `name.pst`: take the .pst when only it exists.
inline fs::path fix_pkk_typo(fs::path p) {
  if (!fs::exists(p) && p.extension() == ".pkk") {
    fs::path pst = p;
    pst.replace_extension(".pst");
    if (fs::exists(pst)) p = pst;
  }
  return p;
}

// A packed station: a .pst (or .paperboat-pkg, or the .pkk typo) file.
inline bool is_package(const fs::path& p) {
  return fs::is_regular_file(p) &&
         (p.extension() == ".pst" || p.extension() == ".paperboat-pkg" || p.extension() == ".pkk");
}

// `--var k=v` for each of the run's variables.
inline void append_vars(std::vector<std::string>& args, const StationRunOptions& opts) {
  for (const auto& [k, v] : opts.vars) {
    args.push_back("--var");
    args.push_back(k + "=" + v);
  }
}

// What a failed helper process said: its stdout, else its stderr.
inline const std::string& output_of(const ProcessResult& r) {
  return !r.stdout_text.empty() ? r.stdout_text : r.stderr_text;
}

// Why a cmake step failed: what it wrote to stderr, else stdout. With neither it most likely never
// started (a package install with no CMake on PATH), which used to print an empty reason.
inline std::string cmake_failure(const ProcessResult& r) {
  if (!r.stderr_text.empty()) return r.stderr_text;
  if (!r.stdout_text.empty()) return r.stdout_text;
  return "cmake gave no output (exit " + std::to_string(r.exit_code) + "); is CMake 3.25+ installed and on PATH?";
}

// When a process started (Linux: /proc/<pid>/stat field 22, clock ticks since boot; macOS: proc_pidinfo's start time,
// in microseconds since the epoch); 0 where unknown. A record keeps it, so a PID reused by another process after ours
// died is never taken for ours.
inline long long process_start(int pid) {
#ifdef __APPLE__
  struct proc_bsdinfo info{};
  if (proc_pidinfo(pid, PROC_PIDTBSDINFO, 0, &info, sizeof info) != static_cast<int>(sizeof info)) return 0;
  return static_cast<long long>(info.pbi_start_tvsec) * 1000000 + static_cast<long long>(info.pbi_start_tvusec);
#elif defined(__linux__)
  std::ifstream in("/proc/" + std::to_string(pid) + "/stat");
  const std::string stat((std::istreambuf_iterator<char>(in)), {});
  const auto end = stat.rfind(')');  // the name in (...) may hold spaces: count the fields after it, from field 3
  if (end == std::string::npos) return 0;
  std::istringstream fields(stat.substr(end + 1));
  std::string field;
  for (int i = 3; i <= 22 && fields >> field; ++i)
    if (i == 22) return std::strtoll(field.c_str(), nullptr, 10);
#endif
  (void)pid;
  return 0;
}

#ifdef _WIN32
constexpr char kPathSep = ';';
#else
constexpr char kPathSep = ':';
#endif

// A failure in one line a wait screen can show: the compiler's first "error:" line, else the last
// line said; at most 300 characters. The whole output stays in the log.
inline std::string headline(const std::string& text) {
  std::istringstream in(text);
  std::string line, first_error, last;
  while (std::getline(in, line)) {
    if (line.find_first_not_of(" \t\r") == std::string::npos) continue;
    if (first_error.empty() && line.find("error:") != std::string::npos) first_error = line;
    last = line;
  }
  std::string out = first_error.empty() ? last : first_error;
  if (const auto start = out.find_first_not_of(" \t"); start != std::string::npos) out.erase(0, start);
  return out.size() > 300 ? out.substr(0, 297) + "…" : out;
}

// Run scripts/package_station.py, streamed with no timeout (a .pst with bundled deps takes as long
// as it takes): its stderr progress lines go to `progress` as they come, if given, and its other stderr lines (what a
// module build says, paperboat#300) to `message`, and are kept as error text too.
inline ProcessResult run_packer(const std::vector<std::string>& args, const fs::path& cwd,
                                const std::vector<std::pair<std::string, std::string>>& env,
                                const PackProgress& progress, const PackMessage& message = {}) {
  ProcessResult r;
  r.exit_code = ProcessRunner::run_stream(args, cwd, env, [&](std::string_view stream, std::string_view line) {
    std::string& text = stream == "stdout" ? r.stdout_text : r.stderr_text;
    if (stream == "stderr") {
      try {
        const auto j = json::parse(line);
        const int files = j.at("files").get<int>(), total = j.at("total").get<int>();
        const auto bytes = j.at("bytes").get<uint64_t>();
        if (progress) progress(files, total, bytes);
        return;
      } catch (const std::exception&) {
      }  // not a progress line: keep it as error text
      if (message) message(std::string(line));
    }
    text.append(line);
    text += '\n';
  });
  return r;
}

// The runtime dir, made if missing: the user's alone (0700), as paperboatd makes it (records.cpp).
fs::path made_runtime_dir();
// The process a record of ours (a station's, a page server's) says holds `port`; 0 when none does (records.cpp).
int recorded_pid(int port);

}  // namespace paperboat::core::station_manager_detail
