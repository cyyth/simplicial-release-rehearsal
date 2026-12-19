// A station's server: one Session per WebSocket connection, and plain HTTP on the same port for
// a web station (the station's own page, GUIDELINES §6.4) and its bridge script. The page's own
// server is web/page_server.cpp; this file and web/ are the only ones that know sockets.

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include <ixwebsocket/IXHttpServer.h>
#include <ixwebsocket/IXNetSystem.h>

#include "paperboat/toolkit/installer.hpp"
#include "paperboat/toolkit/platform.hpp"
#include "paperboat/core/process.hpp"
#include "paperboat/core/remote.hpp"
#include "paperboat/core/said.hpp"
#include "paperboat/core/server.hpp"
#include "paperboat/core/station_manager.hpp"
#include "web/http.hpp"
#include "web/live_lists.hpp"

namespace paperboat::core {

extern const char* const kStationJs;  // web/station.js, embedded at build time

using namespace web;

namespace {

// Shared scratchpads serve the authenticated gateway only, including after a browser signs out.
bool station_access(const ix::WebSocketHttpHeaders& headers) {
  if (!this_computer(headers)) return false;
  const char* secret = std::getenv("PAPERBOAT_STATION_TOKEN");
  return !secret || (*secret && constant_time_eq(header_value(headers, "X-Paperboat-Station-Token"), secret));
}

// GET /paperboat/station.js: the bridge. GET /<page's folder>/…: a file of the web station,
// only from inside that folder. Everything else is 404: the engine is not a file server.
ix::HttpResponsePtr http(const PageInfo& station, const ix::HttpRequestPtr& request) {
  const std::string path = decode(request->uri.substr(0, request->uri.find('?')));
  if (path == "/paperboat/station.js") return respond(200, "text/javascript; charset=utf-8", kStationJs);
  if (station.station_page.empty() || path.size() < 2) return refuse(404, say("simplicial.msg.not-found"));
  std::error_code ec;
  const fs::path root = fs::weakly_canonical(station.dir / fs::path(station.station_page).parent_path(), ec);
  const fs::path file = fs::weakly_canonical(station.dir / path.substr(1), ec);
  const auto inside = file.lexically_relative(root);
  if (ec || inside.empty() || *inside.begin() == ".." || !fs::is_regular_file(file))
    return refuse(404, say("simplicial.msg.not-found"));
  std::ifstream in(file, std::ios::binary);
  std::stringstream body;
  body << in.rdbuf();
  return respond(200, content_type(file), body.str());
}

}  // namespace

struct Server::State {
  State(Server::Pages p, int at)
      : pages(std::move(p)), info_page(pages()), station(info_page->info()), port(at), server(at, "127.0.0.1") {}
  Server::Pages pages;  // a page for each connection's session
  std::unique_ptr<Page> info_page;  // one more, for what the station is (its page's files, the running record)
  const PageInfo& station;
  int port;
  ix::HttpServer server;  // also upgrades WebSocket connections, on the same port
  std::mutex mutex;
  std::map<std::string, std::unique_ptr<Session>> sessions;  // by connection id
  LiveLists live;  // Julix's variables, shared by every session
  std::unique_ptr<PackageWatch> packages;  // toolkits installed anywhere while it serves (paperboat#258)

  void toolkits_changed(const json& change) {
    std::vector<Session*> targets;
    {
      std::lock_guard lock(mutex);
      for (auto& [id, session] : sessions) targets.push_back(session.get());
    }
    for (Session* session : targets) session->toolkits_changed(change);
  }

  // paperboatd's engine news (Podman starting, its machine missing…): every page says it once
  void engine_event(const json& event) {
    std::vector<Session*> targets;
    {
      std::lock_guard lock(mutex);
      for (auto& [id, session] : sessions) targets.push_back(session.get());
    }
    for (Session* session : targets) session->engine_event(event);
  }

  void broadcast_remote() {
    std::vector<Session*> targets;
    json message;
    {
      std::lock_guard lock(mutex);
      message = live.message();
      for (auto& [id, session] : sessions) targets.push_back(session.get());
    }
    for (Session* session : targets) session->send_message(message);
  }

  void publish_remote(const std::string& connection, const json& variables, const std::string& label) {
    {
      std::lock_guard lock(mutex);
      live.set(connection, variables, label);
    }
    broadcast_remote();
  }

  void clear_remote(const std::string& connection) {
    {
      std::lock_guard lock(mutex);
      if (!live.drop(connection)) return;
    }
    broadcast_remote();
  }
};

Server::Server(const Station& station, int port) : Server([&station] { return native_page(station); }, port) {}

Server::Server(Pages pages, int port) : state_(std::make_unique<State>(std::move(pages), port)) {
  ix::initNetSystem();
  auto& s = *state_;
  s.server.setOnConnectionCallback(
      guarded_http([&s](const ix::HttpRequestPtr& request, const std::shared_ptr<ix::ConnectionState>&) {
        if (!station_access(request->headers)) return refuse(403, say("simplicial.msg.not-here"));
        const std::string path = decode(request->uri.substr(0, request->uri.find('?')));
        if (path == "/variables.remote") {
          json variables;
          std::string label;
          {
            std::lock_guard lock(s.mutex);
            variables = s.live.merged;
            label = s.live.label;
          }
          return respond(200, "application/json", json{{"source", label}, {"variables", variables}}.dump());
        }
        return http(s.station, request);
      }));
  s.server.setOnClientMessageCallback(guarded_ws([&s](std::shared_ptr<ix::ConnectionState> conn, ix::WebSocket& ws,
                                                      const ix::WebSocketMessagePtr& msg) {
    const std::string& id = conn->getId();
    if (msg->type == ix::WebSocketMessageType::Open && !station_access(msg->openInfo.headers)) {
      ws.close(4403, "not from a page on this computer");  // no session: what it sends next goes nowhere
    } else if (msg->type == ix::WebSocketMessageType::Open) {
      // sendText is thread-safe in IXWebSocket, so runs can send from their own thread.
      auto session = std::make_unique<Session>(
          s.pages(), [&ws](const std::string& text) { ws.sendText(text); },
          [&s, id](const json& variables, const std::string& label) { s.publish_remote(id, variables, label); },
          [&s] {
            std::lock_guard lock(s.mutex);
            return s.live.merged;
          });
      Session* created = nullptr;
      json remote_snapshot;
      std::string remote_label;
      {
        std::lock_guard lock(s.mutex);
        created = session.get();
        s.sessions[id] = std::move(session);
        remote_snapshot = s.live.merged;
        remote_label = s.live.label;
      }
      // A client that opens gets what Julix shares now, none too: the page takes them only from here (#175).
      if (created)
        created->send_message({{"type", "variables.remote"}, {"source", remote_label}, {"variables", remote_snapshot}});
    } else if (msg->type == ix::WebSocketMessageType::Close) {
      std::unique_ptr<Session> gone;  // destroyed outside the lock: joins its run
      {
        std::lock_guard lock(s.mutex);
        if (auto it = s.sessions.find(id); it != s.sessions.end()) gone = std::move(it->second), s.sessions.erase(it);
      }
      s.clear_remote(id);
      // A run's own send can be what finds the socket closed: this callback then runs on the
      // run's thread, which can't join itself (that aborted the station). Mute the session and
      // let another thread stop and join it.
      if (gone && gone->on_own_thread()) {
        gone->close();
        std::thread([dying = std::move(gone)]() mutable { dying.reset(); }).detach();
      }
    } else if (msg->type == ix::WebSocketMessageType::Message) {
      Session* session = nullptr;
      {
        std::lock_guard lock(s.mutex);
        if (auto it = s.sessions.find(id); it != s.sessions.end()) session = it->second.get();
      }
      if (session) session->on_message(msg->str);  // each connection has its own callback thread
    }
  }));
}

Server::~Server() { stop(); }

const std::string& Server::engine() const { return state_->station.engine; }

std::string Server::start() {
  if (auto [ok, error] = state_->server.listen(); !ok) return error;
  state_->server.start();

  const PageInfo& info = state_->station;
  RunningStation rb;
  rb.port = state_->port;
  rb.pid = platform::current_pid();
  rb.engine = info.engine;
  rb.domain = info.domain;
  rb.cwd = std::filesystem::current_path();
  rb.station_dir = info.dir;
  rb.executable = "";
  rb.ws_url = "ws://localhost:" + std::to_string(state_->port);
  rb.started_at = 0;
  StationManager::register_running_station(rb);
  // a toolkit installed, updated or removed anywhere: each page hears it and offers a restart (paperboat#258)
  state_->packages =
      std::make_unique<PackageWatch>([s = state_.get()](const json& change) { s->toolkits_changed(change); },
                                     [s = state_.get()](const json& event) { s->engine_event(event); });

  set_restart_handler([this] {
    StationManager::unregister_running_station(state_->port);
    state_->server.stop();
    exec_remembered_args();
  });
  return {};
}

void Server::stop() {
  StationManager::unregister_running_station(state_->port);
  state_->packages.reset();
  set_restart_handler(nullptr);
  state_->server.stop();
  std::lock_guard lock(state_->mutex);
  state_->sessions.clear();
}

int serve(const Station& station, int port) {
  return serve([&station] { return native_page(station); }, port);
}

int serve(Server::Pages pages, int port) {
  toolkit::paperboat_in_background();  // long-lived: a slow paperboat never holds a page
  Server server(std::move(pages), port);
  if (auto error = server.start(); !error.empty()) {
    std::cerr << "cannot listen on port " << port << ": " << error << '\n';
    return 1;
  }
  std::cout << "simplicial station (" << server.engine() << ") on ws://localhost:" << port << std::endl;
  for (;;) std::this_thread::sleep_for(std::chrono::hours(1));
}

}  // namespace paperboat::core
