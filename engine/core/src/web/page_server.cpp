// The page server: Simplicial's page, its routes (hub_routes.cpp, package_routes.cpp, station_routes.cpp,
// workspace_routes.cpp), the toolkits' web parts, and Julix's variables for a page with no station.

#include "page_server.hpp"
#include "live_flow.hpp"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <csignal>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <mutex>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include <ixwebsocket/IXHttpServer.h>
#include <ixwebsocket/IXNetSystem.h>

#include "paperboat/toolkit/installer.hpp"
#include "paperboat/toolkit/platform.hpp"
#include "paperboat/core/examples.hpp"
#include "paperboat/core/hubs.hpp"
#include "paperboat/core/process.hpp"
#include "paperboat/core/said.hpp"
#include "paperboat/core/server.hpp"
#include "paperboat/core/station_manager.hpp"
#include "paperboat/core/workspace.hpp"
#include "live_lists.hpp"

namespace paperboat::core {

using namespace web;

namespace {

// Whether this request is a page load: a browser's navigation says `text/html` first among what it accepts (the
// Launcher's window as much as a tab). A program that probes the server (curl, fetch, a readiness loop) says nothing or
// `*/*`, and is not the window the one redirect to a package is for.
bool asks_for_html(const ix::HttpRequestPtr& request) {
  const auto accept = request->headers.find("Accept");
  if (accept == request->headers.end()) return false;
  std::string wanted = accept->second;
  std::transform(wanted.begin(), wanted.end(), wanted.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return wanted.find("text/html") != std::string::npos;
}

// The Station dialog lists what is running, like `paperboat list --json` does.
ix::HttpResponsePtr station_list(const Ask&) {
  nlohmann::json out = nlohmann::json::array();
  for (const auto& b : StationManager::list_running_stations()) {
    out.push_back({{"name", b.domain.empty() ? b.engine : b.domain},
                   {"engine", b.engine},
                   {"domain", b.domain},
                   {"port", b.port},
                   {"url", b.ws_url.empty() ? "ws://localhost:" + std::to_string(b.port) : b.ws_url}});
  }
  return respond(200, "application/json", out.dump());
}

// What each station is doing, starting ones included (pb#332), as `paperboat status --json` gives it:
// the wait screen polls it while its station builds.
ix::HttpResponsePtr station_status(const Ask& a) {
  if (!a.gateway.active) return respond(200, "application/json", StationManager::status_json());
  const json raw = json::parse(StationManager::status_json(), nullptr, false);
  json out = {{"stations", json::array()}};
  if (raw.is_object() && raw.contains("stations") && raw["stations"].is_array()) {
    for (const auto& s : raw["stations"]) {
      if (!s.is_object()) continue;
      json row = {{"name", s.value("name", "")}, {"state", s.value("state", "")}, {"port", s.value("port", 0)}};
      if (s.contains("stage") && s["stage"].is_string()) row["stage"] = s["stage"];
      out["stations"].push_back(std::move(row));
    }
  }
  return respond(200, "application/json", out.dump());
}

// The toolkits' web parts (pb#353, simplicial#400), which the page loads at startup (board/toolkits.ts), and their
// files: an installed toolkit's, which `toolkit install` bundled, else the one a station module's build put in the
// paperboat home for a toolkit it links from the build image (paperboat#452; toolkit::web_parts).
constexpr std::string_view kToolkits = "/__paperboat/toolkits";
constexpr std::string_view kToolkitFiles = "/__paperboat/toolkits/";

ix::HttpResponsePtr toolkit_list(const Ask& a) {
  const std::string tk_prefix =
      a.gateway.active ? (a.gateway.base_path + std::string(kToolkits)) : std::string(kToolkits);
  nlohmann::json out = nlohmann::json::array();
  std::error_code te;
  for (const auto& part : toolkit::web_parts(toolkit::find_repo_root())) {
    nlohmann::json t = {{"name", part.name}, {"js", tk_prefix + "/" + part.name + "/index.js"}};
    if (!part.version.empty()) t["version"] = part.version;
    if (fs::is_regular_file(part.dir / "index.css", te)) t["css"] = tk_prefix + "/" + part.name + "/index.css";
    out.push_back(t);
  }
  return respond(200, "application/json", out.dump());
}

ix::HttpResponsePtr toolkit_file(const Ask& a) {
  const std::string rest = a.path.substr(kToolkitFiles.size());  // <name>/<file>
  const auto slash = rest.find('/');
  if (slash != std::string::npos) {
    // web_part_file takes only a toolkit's name (no "..", no "/") and its index.js or index.css, really inside the
    // toolkits folder or the paperboat home's web-parts/ (no link out of them)
    const fs::path file =
        toolkit::web_part_file(toolkit::find_repo_root(), rest.substr(0, slash), rest.substr(slash + 1));
    if (!file.empty()) {
      std::ifstream in(file, std::ios::binary);
      std::stringstream body;
      body << in.rdbuf();
      return respond(200, content_type(file), body.str());
    }
  }
  return refuse(404, say("simplicial.msg.not-found"));
}

}  // namespace

// Where Julix shares into the page's server (its record's ws_url); the page itself is never a station.
constexpr const char* kSharePath = "/__paperboat/share";

int serve_files(const fs::path& dir, int port, const std::string& host, const fs::path& folder, const fs::path& open) {
  server_id();  // before anything is started: a restart's id leaves the environment
  toolkit::paperboat_in_background();  // long-lived: a slow paperboat never holds a page
  ix::initNetSystem();
  std::error_code ec;
  if (!folder.empty()) {
    if (!fs::is_directory(folder, ec)) {
      std::cerr << "error: " << folder.string() << " is not a folder\n";
      return 1;
    }
    // `paperboat example open` started this server: its folder is that example (paperboat/docs/apps.md)
    if (const char* id = std::getenv("PAPERBOAT_EXAMPLE"); id && *id) examples::opened_at(fs::absolute(folder, ec));
    current_workspace = workspace::place_of(fs::absolute(folder, ec), hubs::known(paperboat_cli()));
    workspace::remember(current_workspace["kind"], current_workspace["root"].get<std::string>(),
                        current_workspace.value("hub", ""));
  }
  // A station package named on the command line (`simplicial <path>.pst`): the first plain load of the page (a request
  // for `/` that accepts HTML) is sent to `/?open=:<its path in the workspace>`, the address a window on a file has, so
  // that window opens on its station's page. Other requests for `/` (a readiness probe) leave it for the window.
  std::string launch;
  if (!open.empty()) {
    const auto rel = hubs::path_in(fs::path(current_workspace.value("root", "")), fs::absolute(open, ec));
    if (!rel || !rel->ends_with(".pst")) {
      std::cerr << "error: " << open.string() << " is not a station package (.pst) in " << folder.string() << '\n';
      return 1;
    }
    launch = "/?open=" + web::percent_encoded(":" + *rel);
  }
  std::atomic<bool> launched = launch.empty();
  const fs::path root = fs::weakly_canonical(dir, ec);
  ix::HttpServer server(port, host);
  // Julix's variables (server/share.ts) without a station: Julix finds this server by its record, as it finds a
  // station, and sends `variables.set` with its `source` on a WebSocket; the page reads them here
  // (/__paperboat/variables.remote) and hands them to its station, a later one too.
  std::mutex live_mutex;
  LiveLists live;
  // Every route, in the order they are tried (answer): Julix's variables, the hubs' and their subjects', then what
  // runs and the toolkits' web parts. A path none takes is a file of the page.
  std::vector<Route> routes = {{"/__paperboat/variables.remote", Match::exact, Guard::page, [&](const Ask&) {
                                  std::lock_guard lock(live_mutex);
                                  return respond(200, "application/json",
                                                 json{{"source", live.label}, {"variables", live.merged}}.dump());
                                }}};
  for (auto& route : hub_routes()) routes.push_back(std::move(route));
  routes.insert(routes.end(), {{"/__paperboat/stations", Match::exact, Guard::page, station_list, false},
                               {"/__paperboat/status", Match::exact, Guard::page, station_status, false},
                               {kToolkits, Match::exact, Guard::page, toolkit_list, true},
                               {kToolkitFiles, Match::prefix, Guard::page, toolkit_file, true}});
  server.setOnClientMessageCallback(
      guarded_ws([&](std::shared_ptr<ix::ConnectionState> conn, ix::WebSocket& ws, const ix::WebSocketMessagePtr& msg) {
        const std::string& id = conn->getId();
        // Julix comes to the record's path; anything else is a page taking this server for its station: it isn't one, and
        // the close lets the page say so (Choose a station)
        if (msg->type == ix::WebSocketMessageType::Open && msg->openInfo.uri != kSharePath)
          return ws.close(4404, "not a station");
        // what Julix shares is this computer's own (#174)
        if (msg->type == ix::WebSocketMessageType::Open &&
            (std::getenv("PAPERBOAT_GATEWAY_TOKEN") || !from_here(conn->getRemoteIp()) ||
             !this_computer(msg->openInfo.headers)))
          return ws.close(4403, "only for this computer");
        std::lock_guard lock(live_mutex);
        if (msg->type == ix::WebSocketMessageType::Close) {
          live.drop(id);
        } else if (msg->type == ix::WebSocketMessageType::Message) {
          const json m = json::parse(msg->str, nullptr, false);
          if (m.is_object() && m.value("type", "") == "variables.set" && m.contains("source") &&
              m["source"].is_string() && !m["source"].get<std::string>().empty())
            live.set(id, m.value("variables", json::array()), m["source"].get<std::string>());
        }
      }));
  server.setOnConnectionCallback(guarded_http([&root, &routes, &launch, &launched](
                                                  const ix::HttpRequestPtr& request,
                                                  const std::shared_ptr<ix::ConnectionState>& conn) {
    const GatewayContext gateway = gateway_context(request, conn->getRemoteIp());
    if (gateway.rejected) return refuse(403, say("simplicial.msg.not-here"));
    std::string path = decode(request->uri.substr(0, request->uri.find('?')));
    // Loopback revocation endpoint for Paperboat's shared-hub gateway (paperboat#724).
    if (path == "/_paperboat/revoke") {
      if (!gateway.active) return refuse(403, say("simplicial.msg.not-here"));
      if (request->method != "POST") return refuse(405, say("simplicial.msg.post-from-page", {{"what", ""}}));
      return revoke_live(request->body);
    }
    if (gateway.active) {
      if (gateway.hub_id.empty() || gateway.person_id.empty() || gateway.session_id.empty())
        return refuse(403, say("simplicial.msg.not-here"));
    } else if (!this_computer(request->headers)) {
      return refuse(403, say("simplicial.msg.not-here"));
    }
    if (auto answered = answer(routes, path, request, conn->getRemoteIp(), gateway)) return answered;
    // the redirect is spent only by a page load: a probe of `/` before it (not an HTML request) is answered as ever
    if (!gateway.active && request->method == "GET" && request->uri == "/" && asks_for_html(request) &&
        !launched.exchange(true)) {
      auto to = respond(302, "text/plain", "");
      to->headers["Location"] = launch;
      return to;
    }
    if (gateway.active && path.starts_with("/__paperboat/")) return refuse(403, say("simplicial.msg.not-here"));
    std::error_code e;
    fs::path file = fs::weakly_canonical(root / (path.size() > 1 ? path.substr(1) : "index.html"), e);
    const auto inside = file.lexically_relative(root);
    if (e || inside.empty() || *inside.begin() == "..") return refuse(404, say("simplicial.msg.not-found"));
    if (!fs::is_regular_file(file)) file = root / "index.html";  // the app's own routes
    std::ifstream in(file, std::ios::binary);
    if (!in) return refuse(404, say("simplicial.msg.not-found"));
    std::stringstream body;
    body << in.rdbuf();
    std::string text = body.str();
    if (file.filename() == "index.html") {
      if (const auto at = text.find("<html"); at != std::string::npos) {
        if (gateway.active) {
          std::string attrs = " data-guest=\"1\"";
          const auto station = request->headers.find("X-Paperboat-Station");
          if (station != request->headers.end() && station->second.find_first_not_of("0123456789") == std::string::npos)
            attrs += " data-station=\"" + station->second + "\"";
          if (!gateway.base_path.empty()) attrs += " data-base=\"" + escape_html_attr(gateway.base_path) + "\"";
          if (!gateway.hub_base.empty()) attrs += " data-hub-base=\"" + escape_html_attr(gateway.hub_base) + "\"";
          text.insert(at + 5, attrs);
        } else {
          // the page's first frame in the user's theme (a picked light or dark; system: the browser's own), before its script
          const json s = workspace::settings(paperboat_cli());
          const std::string theme = s.contains("theme") && s["theme"].is_string() ? s["theme"].get<std::string>() : "";
          if (theme == "light" || theme == "dark") text.insert(at + 5, " data-theme=\"" + theme + "\"");
        }
      }
    }
    return respond(200, content_type(file), text);
  }));
  if (auto [ok, error] = server.listen(); !ok) {
    std::cerr << "error: cannot serve the web app on port " << port << ": " << error << '\n';
    return 1;
  }
  server.start();
  // the record Julix finds it by (a page's: no station lists it); a stale one goes with its process
  RunningStation page;
  page.port = port;
  page.pid = platform::current_pid();
  page.engine = "page";
  page.page = true;
  page.cwd = fs::current_path(ec);
  page.ws_url = "ws://127.0.0.1:" + std::to_string(port) + kSharePath;
  StationManager::register_running_station(page);
  static int page_port = 0;
  page_port = port;
  // its own stop: a background install's CLI first (by its pid; it runs in a group of its own, so nothing else ends
  // it), then the server goes as it always did
  for (const int sig : {SIGINT, SIGTERM})
    std::signal(sig, [](int) {
      ProcessRunner::end_background();
      StationManager::unregister_running_station(page_port);
      std::_Exit(0);
    });
  std::cout << "Simplicial web app on http://localhost:" << port << "/  (Ctrl+C stops it)" << std::endl;
  server.wait();
  StationManager::unregister_running_station(port);
  return 0;
}

}  // namespace paperboat::core
