#include "page_server.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "paperboat/toolkit/installer.hpp"
#include "paperboat/toolkit/platform.hpp"
#include "paperboat/core/examples.hpp"
#include "paperboat/core/hubs.hpp"
#include "paperboat/core/process.hpp"
#include "paperboat/core/said.hpp"
#include "paperboat/core/server.hpp"
#include "paperboat/core/station_manager.hpp"
#include "paperboat/core/subsystems.hpp"
#include "paperboat/core/workspace.hpp"

namespace paperboat::core::web {

namespace {

// Where the page server writes the log of a station it started (`station/start`), by its port.
fs::path start_log(int port) {
  return platform::runtime_dir() / ("simplicial-station-" + std::to_string(port) + ".log");
}

bool sha256_text(const std::string& value) {
  return value.size() == 64 && std::ranges::all_of(value, [](unsigned char c) { return std::isxdigit(c); });
}

bool same_sha256(const std::string& a, const std::string& b) {
  return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](unsigned char x, unsigned char y) {
           return std::tolower(x) == std::tolower(y);
         });
}

// The port of the host that runs the package at `package` with this digest already (a live host, or one starting), else
// 0: a package is one host, the one its path and digest name (hubs::found matches a host to a package the same way).
int running_host(const fs::path& package, const std::string& sha256) {
  std::error_code ec;
  const fs::path wanted = fs::weakly_canonical(package, ec);
  if (ec) return 0;
  const auto same = [&](const fs::path& at, const std::string& digest) {
    std::error_code each;
    return !at.empty() && same_sha256(digest, sha256) && fs::weakly_canonical(at, each) == wanted && !each;
  };
  for (const auto& host : StationManager::list_running_stations())
    if (same(host.package_path, host.package_sha256)) return host.port;
  for (const auto& start : StationManager::list_starting_stations())
    if (start.state != "failed" && start.port > 0 && same(start.package_path, start.package_sha256)) return start.port;
  return 0;
}

}  // namespace

// A flow's station (plans/2026-11-26_12-55_psf_pst_rework.md), for this computer only:
// GET /__paperboat/station/find?hub=&path=<psf> (or &name=&version=): where it is (hubs::find);
// POST /__paperboat/station/start?hub=&path=<pst or station folder> (or ?name=&version=, an installed one), from
// the page: `paperboat start` it on a free port, in the background, and answer {port, url} (the page then waits on
// /__paperboat/status), or, for a .pst already running (its path and digest), that host's; GET /__paperboat/station/
// log?port=: what a start the page asked for wrote.
ix::HttpResponsePtr station_route(const std::string& path, const ix::HttpRequestPtr& request, const std::string& cli) {
  const std::string id = query(request->uri, "hub"), rel = query(request->uri, "path");
  const std::string name = query(request->uri, "name"), version = query(request->uri, "version");
  std::error_code ec;
  const fs::path root = root_of(cli, request->uri);
  if ((!id.empty() || !query(request->uri, "folder").empty()) && (root.empty() || !fs::is_directory(root, ec)))
    return refuse(404, say("simplicial.msg.no-hub-or-folder"));
  if (path == "/__paperboat/station/find") {
    if (rel.empty() && name.empty())
      return refuse(400, say("simplicial.msg.request", {{"why", "a flow's path or a station's name"}}));
    return respond(200, "application/json", hubs::find(root, rel, name, version, hubs::elsewhere()).dump());
  }
  if (path == "/__paperboat/station/log") {
    const std::string port = query(request->uri, "port");
    if (port.empty() || port.find_first_not_of("0123456789") != std::string::npos || port.size() > 5)
      return refuse(400, say("simplicial.msg.request", {{"why", "a port"}}));
    std::ifstream in(start_log(std::stoi(port)), std::ios::binary);
    std::stringstream body;
    body << in.rdbuf();
    return respond(200, "text/plain; charset=utf-8", body.str());
  }
  // POST /__paperboat/station/install?port=: the start on that port failed for optional toolkits it needs (its
  // status' `missing`): install them as `simplicial toolkit install` does (each brings what it requires), then start
  // the station again on that port. Answered at once (202), as /start is (#136): the install (a clone and a build,
  // minutes on a slow machine) goes on in the background, and its start record says how it goes: state
  // `installing`, the toolkit at hand as its stage, a failure kept with its message. The page waits on
  // /__paperboat/status as for any start, and Show log reads the start's log, which gets the install's lines.
  if (path == "/__paperboat/station/install") {
    if (request->method != "POST" || !from_page(request))
      return refuse(405, say("simplicial.msg.post-from-page", {{"what", " installs a toolkit"}}));
    const std::string port = query(request->uri, "port");
    if (port.empty() || port.find_first_not_of("0123456789") != std::string::npos || port.size() > 5)
      return refuse(400, say("simplicial.msg.request", {{"why", "a port"}}));
    // one install at a time: two windows waiting on the same station would clone into the same stage folder; the
    // second then finds the install the first one began in place of the failure, and nothing to install
    static std::mutex taking;
    static std::atomic<bool> busy = false;
    const std::lock_guard one(taking);
    if (busy) return refuse(409, say("simplicial.msg.install-busy"));
    std::optional<StartingStation> failed;
    for (const auto& b : StationManager::list_starting_stations())
      if (b.port == std::stoi(port)) failed = b;  // the latest on the port
    if (!failed || failed->state != "failed" || failed->missing.empty())
      return refuse(404, say("simplicial.msg.no-missing-toolkit"));
    // the failure is answered: an install of this server's in its place (alive while this server is), now, so
    // nothing reads the failure in between
    StartingStation installing = *failed;
    installing.pid = platform::current_pid();
    installing.state = "installing";
    installing.stage = "installing " + failed->missing.front();
    installing.error.clear();
    installing.started_at_ms = 0;  // a new start on the port: the failure goes
    StationManager::write_start_record(installing);
    busy = true;
    std::thread([installing, was = failed->pid, port = std::stoi(port)]() mutable {
      // what it does goes to the start's log, which the wait screen's Show log reads; one an earlier install brought
      // with it (control brings optimization) is skipped, not built again
      std::ofstream log(start_log(port), std::ios::app);
      const auto line = [&](std::string_view level, std::string_view text) {
        log << "[" << level << "] " << text << std::endl;
      };
      const auto fail = [&](const std::string& why) {
        line("error", why);
        StationManager::remove_start_record(installing.pid);
        installing.pid =
            was;  // a failure needs no live process; the record of this server's pid is for its next install
        installing.state = "failed";
        installing.error = why;
        installing.missing.clear();  // installed or not, Install again would do the same: Show log says why
        StationManager::write_start_record(installing);
        busy = false;
      };
      // nothing it throws may leave the thread: that ends the page server (a toolkits folder it can't write, say)
      try {
        for (const auto& toolkit_name : installing.missing) {
          const auto all = toolkit::list_toolkits(toolkit::find_repo_root());
          if (std::ranges::any_of(
                  all, [&](const toolkit::ToolkitEntry& t) { return t.name == toolkit_name && t.installed; }))
            continue;
          installing.stage = "installing " + toolkit_name;
          StationManager::write_start_record(installing);
          if (const auto r = toolkit::install_toolkit(toolkit_name, {}, {}, {}, line); !r.ok)
            return fail(toolkit_name + ": " + r.message);
        }
        const int pid = ProcessRunner::run_detached(
            {platform::exe_path().string(), "start", installing.dir.string(), "--port", std::to_string(port)}, {}, {},
            start_log(port));
        if (pid <= 0) return fail("can't start " + installing.name);
        StationManager::remove_start_record(installing.pid);  // the new start writes its own
        busy = false;
      } catch (const std::exception& err) {
        fail(std::string("the install stopped: ") + err.what());
      }
    }).detach();
    return respond(202, "application/json", json{{"port", std::stoi(port)}}.dump());
  }
  if (path != "/__paperboat/station/start") return refuse(404, say("simplicial.msg.not-found"));
  if (request->method != "POST" || !from_page(request))
    return refuse(405, say("simplicial.msg.post-from-page", {{"what", " starts a station"}}));
  fs::path target;
  std::string package_sha256;
  if (!root.empty()) {
    const auto at = hubs::inside(root, rel);
    if (!at ||
        !(at->extension() == ".pst" ? fs::is_regular_file(*at, ec) : fs::is_regular_file(*at / "station.toml", ec)))
      return refuse(400, say("simplicial.msg.not-a-station"));
    target = *at;
    if (target.extension() == ".pst") {
      const auto packages = hubs::stations({target});
      if (packages.size() != 1 || !sha256_text(packages.front().sha256))
        return refuse(400, say("simplicial.msg.not-a-station"));
      package_sha256 = packages.front().sha256;
      const std::string requested_sha256 = query(request->uri, "sha256");
      if (!requested_sha256.empty() && !sha256_text(requested_sha256))
        return refuse(400, say("simplicial.msg.request", {{"why", "a SHA-256 package digest"}}));
      if (!requested_sha256.empty() && !same_sha256(requested_sha256, package_sha256))
        return respond(409, "text/plain; charset=utf-8",
                       "The selected package changed while it was opening. Choose the current package again.");
      workspace::remember("file", target, id);
    } else if (!query(request->uri, "sha256").empty()) {
      return refuse(400, say("simplicial.msg.request", {{"why", "a digest only for a .pst package"}}));
    }
  } else {
    const json f = hubs::find({}, "", name, version, hubs::elsewhere());
    if (!f.contains("found") || f["found"]["where"] != "installed")
      return refuse(404, say("simplicial.msg.no-installed-station", {{"name", name}}));
    target = f["found"].value("path", "");
  }
  // the package opened again, from this window or another: its host is running, so it is that one, never another
  if (!package_sha256.empty())
    if (const int running = running_host(target, package_sha256); running > 0)
      return respond(200, "application/json",
                     json{{"port", running}, {"url", "ws://localhost:" + std::to_string(running)}}.dump());
  const int port = StationManager::find_free_port(51301, 51399);
  if (port <= 0) return refuse(503, say("simplicial.msg.no-station-port"));
  std::vector<std::pair<std::string, std::string>> env;
  if (!package_sha256.empty()) env.emplace_back("PAPERBOAT_START_PACKAGE_SHA256", package_sha256);
  const int pid = ProcessRunner::run_detached(
      {platform::exe_path().string(), "start", target.string(), "--port", std::to_string(port)}, {}, env,
      start_log(port));
  if (pid <= 0) return refuse(500, say("simplicial.msg.cant-start", {{"name", target.filename().string()}}));
  return respond(200, "application/json",
                 json{{"port", port}, {"url", "ws://localhost:" + std::to_string(port)}}.dump());
}

}  // namespace paperboat::core::web
