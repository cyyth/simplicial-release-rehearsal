// The page server is the sole writer for a live flow. The canvas and its
// variable definitions share a revision. The remaining fields stay on the server.
#include "live_flow.hpp"

#include <chrono>
#include <deque>
#include <fstream>
#include <map>
#include <limits>
#include <set>
#include <sstream>

#include "paperboat/core/examples.hpp"
#include "paperboat/core/hubs.hpp"
#include "paperboat/core/server.hpp"
#include "paperboat/toolkit/expression.hpp"
#include "paperboat/toolkit/variables.hpp"

namespace paperboat::core::web {

std::mutex file_writer;

namespace {
using Clock = std::chrono::steady_clock;
struct FlowRoom {
  std::string session = fresh_server_id();
  std::string bytes;
  json document;
  int version = 0;
  std::deque<json> log;
  std::map<std::string, Clock::time_point> windows;
};
std::map<fs::path, FlowRoom> rooms;

void expire() {
  const auto stale = Clock::now() - std::chrono::seconds(15);
  for (auto& [file, room] : rooms) std::erase_if(room.windows, [&](const auto& entry) { return entry.second < stale; });
  std::erase_if(rooms, [](const auto& entry) { return entry.second.windows.empty(); });
}

std::string read_flow(const fs::path& file) {
  std::error_code ec;
  if (!fs::is_regular_file(file, ec)) return {};
  std::ifstream input(file, std::ios::binary);
  std::ostringstream bytes;
  bytes << input.rdbuf();
  return input.bad() ? "" : bytes.str();
}

bool named(const json& id) { return id.is_string() && id != ""; }

// Keep the graph nested: extensions on it must never collide with file fields.
json shared(const json& doc) {
  json state = {{"flow", doc.at("flow")}};
  if (doc.contains("variables")) state["variables"] = doc["variables"];
  if (doc.contains("overrides") && doc["overrides"].contains("variables"))
    state["variableOverrides"] = doc["overrides"]["variables"];
  return state;
}

void apply_shared(json& doc, const json& state) {
  doc["flow"] = state.at("flow");
  if (state.contains("variables")) doc["variables"] = state["variables"];
  else doc.erase("variables");
  if (state.contains("variableOverrides")) {
    doc["overrides"]["variables"] = state["variableOverrides"];
  } else if (doc.contains("overrides") && doc["overrides"].erase("variables") && doc["overrides"].empty()) {
    doc.erase("overrides");
  }
}

// A station or a live source can supply names absent from the file. Only
// reject dangling references to definitions this step actually removes.
bool valid_variables(const json& before, const json& after) {
  for (const auto& [key, _] : after.items())
    if (key != "flow" && key != "variables" && key != "variableOverrides") return false;
  if (after.contains("variableOverrides") && !after["variableOverrides"].is_object()) return false;
  const auto empty = json::array();
  const auto& old = before.contains("variables") ? before["variables"] : empty;
  const auto& vars = after.contains("variables") ? after["variables"] : empty;
  if (!old.is_array() || !vars.is_array()) return false;
  if (old == vars) return true;
  std::set<std::string> removed, names;
  for (const auto& v : old) {
    if (!v.contains("name") || !named(v["name"])) return false;
    removed.insert(v["name"].get<std::string>());
  }
  for (const auto& v : vars) {
    if (!v.contains("name") || !named(v["name"]) || !named(v.value("type", json()))) return false;
    const auto name = v["name"].get<std::string>();
    if (!toolkit::valid_variable_name(name) || !names.insert(name).second) return false;
    removed.erase(name);
  }
  if (removed.empty()) return true;
  const auto dangling = [&](const json& value) {
    if (value.contains("var") && (!value["var"].is_string() || removed.contains(value["var"].get<std::string>())))
      return true;
    if (value.contains("expr") && value["expr"].is_string())
      for (const auto& name : toolkit::Expression::free_names(value["expr"].get<std::string>()))
        if (removed.contains(name)) return true;
    return false;
  };
  for (const auto& v : vars)
    if (dangling(v)) return false;
  for (const auto& v : after.value("variableOverrides", json::object()))
    if (dangling(v)) return false;
  for (const auto& n : after.at("flow").at("nodes"))
    for (const auto& p : n.value("params", json::object()))
      if (dangling(p)) return false;
  return true;
}

// Port types and exclusivity depend on the station's catalog (checked on
// the page). Here guard the persistent identities, including linked ports
// whose blocks are deliberately absent from the collapsed file.
bool valid(const json& g) {
  if (!g.is_object() || !g.contains("nodes") || !g["nodes"].is_array() || !g.contains("edges") ||
      !g["edges"].is_array())
    return false;
  std::set<std::string> ids, links;
  for (const auto& n : g["nodes"]) {
    if (!named(n.at("id")) || !ids.insert(n.at("id").get<std::string>()).second || !named(n.at("type")) ||
        (n.contains("params") && !n["params"].is_object()))
      return false;
    if (n.contains("pos")) {
      const auto& p = n["pos"];
      if (!p.is_array() || p.size() != 2 || !p[0].is_number() || !p[1].is_number()) return false;
    }
  }
  if (g.contains("groups")) {
    if (!g["groups"].is_array()) return false;
    for (const auto& group : g["groups"]) {
      if (!named(group.at("id")) || !ids.insert(group.at("id").get<std::string>()).second) return false;
      if (group.contains("source")) links.insert(group.at("id").get<std::string>());
      for (const auto& id : group.at("nodes"))
        if (!ids.contains(id.get<std::string>())) return false;
    }
  }
  const auto endpoint = [&](const json& pair) {
    if (!pair.is_array() || pair.size() != 2 || !named(pair[0]) || !named(pair[1])) return false;
    const auto id = pair[0].get<std::string>();
    const auto slash = id.find('/');
    return ids.contains(id) ||
           (slash != std::string::npos && slash + 1 < id.size() && links.contains(id.substr(0, slash)));
  };
  std::set<std::string> wires;
  for (const auto& edge : g["edges"]) {
    const auto& from = edge.at("from");
    const auto& to = edge.at("to");
    if (!endpoint(from) || !endpoint(to) || !wires.insert(json::array({from, to}).dump()).second) return false;
    if (edge.contains("points")) {
      if (!edge["points"].is_array()) return false;
      for (const auto& p : edge["points"])
        if (!p.is_array() || p.size() != 2 || !p[0].is_number() || !p[1].is_number()) return false;
    }
  }
  return true;
}

ix::HttpResponsePtr reply(int status, const json& body = json::object()) {
  return respond(status, "application/json", body.dump());
}

}  // namespace

bool editing_live(const fs::path& file) {
  expire();
  return rooms.contains(file);
}

ix::HttpResponsePtr live_flow(const Ask& a) {
  if (a.request->method != "POST" || !from_page(a.request)) return reply(403);
  const auto& uri = a.request->uri;
  const auto hub = query(uri, "hub");
  const auto path = query(uri, "path");
  if (hub.empty() || !query(uri, "folder").empty()) return reply(403);
  const auto request = json::parse(a.request->body, nullptr, false);
  if (!request.is_object()) return reply(400);
  const auto route = request.value("route", "");
  const auto window = request.value("window", "");
  if (window.empty() || window.size() > 128) return reply(400);

  // The workspace can switch in another window. Keep it fixed through the
  // final file check and rename, including a retry or a poll.
  std::scoped_lock lock(file_writer, workspace_lock);
  const auto root = canonical_or_normal(a.root);
  if (!current_workspace.is_object() || current_workspace.value("hub", "") != hub ||
      canonical_or_normal(current_workspace.value("root", "")) != root)
    return reply(403);
  const auto at = hubs::inside(root, path);
  if (!at || at->extension() != ".psf" || *at != root / path || examples::inside(*at)) return reply(403);
  const auto& file = *at;
  expire();
  const auto disk = read_flow(file);
  if (disk.empty()) return reply(404);
  auto it = rooms.find(file);
  if (it != rooms.end() && it->second.bytes != disk) {
    rooms.erase(it);
    it = rooms.end();
  }
  if (it == rooms.end()) {
    if (route != "join" || request.contains("session")) return reply(412);
    auto doc = json::parse(disk, nullptr, false);
    if (!doc.is_object() || doc.value("paperboat", 0) != 1 || !valid(doc.at("flow"))) return reply(422);
    it = rooms.try_emplace(file).first;
    it->second.bytes = disk;
    it->second.document = std::move(doc);
  }
  auto& room = it->second;
  if ((route != "join" || request.contains("session")) && request.value("session", "") != room.session)
    return reply(412);
  if (route == "join") {
    if (!request.contains("session")) {
      auto header = room.document;
      header.erase("flow");
      header.erase("variables");
      if (header.contains("overrides")) {
        header["overrides"].erase("variables");
        if (header["overrides"].empty()) header.erase("overrides");
      }
      if (request.contains("header") && request["header"] != header) return reply(412);
      if (request.contains("expected") && request["expected"] != shared(room.document)) return reply(412);
    }
    room.windows[window] = Clock::now();
    return reply(200, {{"session", room.session},
                       {"epoch", 1},
                       {"version", room.version},
                       {"saved", true},
                       {"text", shared(room.document).dump()},
                       {"windows", room.windows.size()}});
  }
  if (!room.windows.contains(window)) return reply(409);
  if (route == "leave") {
    room.windows.erase(window);
    return reply(200, {{"saved", true}});
  }
  room.windows[window] = Clock::now();
  if (route == "here") return reply(200, {{"version", room.version}, {"windows", room.windows.size()}});
  if (route == "save") return reply(200, {{"saved", true}});
  if (route != "steps" || request.at("epoch") != 1 || !request.at("version").is_number_unsigned()) return reply(400);
  if (request.at("version") > room.version) return reply(400);
  const auto base = request.at("version").get<int>();
  const auto& steps = request.at("steps");
  if (base < 0 || base > room.version || !steps.is_array() || steps.size() > 1000) return reply(400);
  if (base < room.version) {
    // Includes this window's batch when the reply was lost. DocumentSession
    // verifies its nonce and acknowledges that prefix exactly once.
    const auto missing = room.version - base;
    if (missing > static_cast<int>(room.log.size()))
      return reply(409,
                   {{"resync", true}, {"version", room.version}, {"epoch", 1}, {"text", shared(room.document).dump()}});
    json interval = json::array();
    for (auto entry = room.log.end() - missing; entry != room.log.end(); ++entry) interval.push_back(*entry);
    return reply(409, {{"version", room.version}, {"steps", std::move(interval)}});
  }
  if (steps.empty()) return reply(200, {{"version", room.version}});
  const auto batch = request.value("batch", "");
  if (batch.empty() || batch.size() > 128 ||
      room.version > std::numeric_limits<int>::max() - static_cast<int>(steps.size()))
    return reply(400);
  const auto initial = shared(room.document);
  const auto& graph = initial.at("flow");
  const json* next = &initial;
  for (const auto& step : steps) {
    const auto& after = step.at("after");
    if (step.at("before") != *next || !after.contains("flow")) return reply(422);
    const auto& flow = after.at("flow");
    if (!valid(flow) || flow.value("flow", json()) != graph.value("flow", json()) ||
        flow.value("groups", json::array()) != graph.value("groups", json::array()) || !valid_variables(*next, after))
      return reply(422);
    next = &after;
  }
  auto document = room.document;
  apply_shared(document, *next);
  auto bytes = document.dump(2);
  if (auto failure = write_file(file, bytes, [&] { return hubs::inside(root, path) == at && read_flow(file) == disk; }))
    return failure;

  room.document = std::move(document);
  room.bytes = std::move(bytes);
  for (const auto& step : steps) {
    room.log.push_back({{"version", ++room.version}, {"step", step}, {"by", window}, {"batch", batch}});
    if (room.log.size() > 64) room.log.pop_front();
  }
  return reply(200, {{"version", room.version}});
}

}  // namespace paperboat::core::web
