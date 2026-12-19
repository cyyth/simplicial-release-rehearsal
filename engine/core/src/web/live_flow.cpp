// The page server is the sole writer for a live flow. The canvas and its
// variable definitions share a revision. The remaining fields stay on the server.
#include "live_flow.hpp"

#include <chrono>
#include <cctype>
#include <deque>
#include <fstream>
#include <map>
#include <limits>
#include <set>
#include <sstream>

#include "paperboat/core/examples.hpp"
#include "paperboat/core/hubs.hpp"
#include "paperboat/core/server.hpp"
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

using Names = std::set<std::string>;

// Match the identifier boundaries in the page's renameInFormula. Keep
// spacing, numeric exponents and identifiers containing the name intact.
bool visit_names(json& value, const auto& replace) {
  if (value.contains("var")) {
    if (!value["var"].is_string() || value.size() != 1) return false;
    return replace(value["var"].get_ref<std::string&>());
  }
  if (!value.contains("expr") || value["expr"].is_null()) return true;
  if (!value["expr"].is_string()) return false;
  auto& text = value["expr"].get_ref<std::string&>();
  const auto ident = [](unsigned char ch) { return std::isalnum(ch) || ch == '_'; };
  for (std::size_t i = 0; i < text.size();) {
    if (!ident(text[i]) || std::isdigit(static_cast<unsigned char>(text[i])) ||
        (i && (ident(text[i - 1]) || text[i - 1] == '.'))) {
      ++i;
      continue;
    }
    const auto start = i;
    while (i < text.size() && ident(text[i])) ++i;
    auto word = text.substr(start, i - start);
    if (!replace(word)) return false;
    if (text.compare(start, i - start, word) != 0) {
      text.replace(start, i - start, word);
      i = start + word.size();
    }
  }
  return true;
}

bool rebind(json& value, const Names& local, const std::string& from, const std::string& to, bool fixed = false) {
  return visit_names(value, [&](std::string& word) {
    if (local.contains(word)) return true;
    if (word == to) return false; // a reference to another source would be captured
    if (word != from) return true;
    if (fixed || to.empty() || local.contains(to)) return false;
    word = to;
    return true;
  });
}

// Track dependencies rather than expanding formula text. Match resolveMasks:
// a pass updates siblings in declaration order and never substitutes the
// parameter itself. Residual names go to the enclosing scope, once per level.
using Inputs = std::map<std::string, Names>;

Names substitute(const Names& names, const Inputs& scope, const std::string& except = {}) {
  Names out;
  for (const auto& name : names) {
    auto entry = scope.find(name);
    if (name == except || entry == scope.end()) out.insert(name);
    else out.insert(entry->second.begin(), entry->second.end());
  }
  return out;
}

bool collect_names(json& value, Names& names) {
  return visit_names(value, [&](const std::string& name) {
    names.insert(name);
    return true;
  });
}

// A linked file contributes only the dependencies of its blocks. Never
// rename inside that file. Its caller supplies the mask and instance values.
bool graph_inputs(json& flow, const fs::path& root, const fs::path& path, Names& globals, int depth,
                  const std::string& from = {}, const std::string& to = {}) {
  if (depth >= 64) return false;
  std::map<std::string, json> declarations;
  Inputs uses;
  std::map<std::string, const json*> groups;
  std::map<std::string, Names> masks;
  std::map<std::string, std::string> owner;
  if (flow.contains("groups")) {
    for (const auto& g : flow["groups"]) {
      const auto id = g.at("id").get<std::string>();
      groups.emplace(id, &g);
      for (const auto& node : g.at("nodes"))
        if (!owner.emplace(node.get<std::string>(), id).second) return false;
      if (g.contains("values") && !g["values"].is_object()) return false;
      auto mask = g.value("mask", json::array());
      // A linked group only stores its instance values. Resolve sibling
      // parameters from the same hub's .pss without modifying either mask.
      if (g.contains("source")) {
        const auto rel = (path.parent_path() / g.at("source").at("path").get<std::string>()).lexically_normal();
        const auto file = hubs::inside(root, rel.generic_string());
        if (!file || file->extension() != ".pss") return false;
        auto linked = json::parse(read_flow(*file), nullptr, false);
        if (!linked.is_object() || !graph_inputs(linked.at("flow"), root, rel, uses[id], depth + 1)) return false;
        mask = linked.value("params", json::array());
      }
      if (!mask.is_array()) return false;
      for (const auto& m : mask) {
        const auto key = m.at("name").get<std::string>();
        if (m.contains("value") || m.contains("expr") || (g.contains("values") && g["values"].contains(key)))
          masks[id].insert(key);
      }
      declarations[id] = std::move(mask);
    }
  }
  const auto scope = [&](std::string id, Names& local) {
    for (int level = 0; !id.empty(); ++level) {
      if (level >= 64 || !groups.contains(id)) return false;
      const auto& mask = masks[id];
      local.insert(mask.begin(), mask.end());
      id = groups.at(id)->value("parent", "");
    }
    return true;
  };
  for (auto& n : flow.at("nodes")) {
    if (!n.contains("params")) continue;
    Names local;
    const auto& id = owner[n.at("id").get<std::string>()];
    if (!scope(id, local)) return false;
    for (auto& p : n["params"]) {
      if (!from.empty() && !rebind(p, local, from, to)) return false;
      if (!collect_names(p, uses[id])) return false;
    }
  }
  std::map<std::string, Inputs> resolved;
  if (flow.contains("groups")) {
    for (auto& g : flow["groups"]) {
      Names outer;
      if (!scope(g.value("parent", ""), outer)) return false;
      // resolveMasks substitutes siblings, excluding the parameter itself.
      const auto local = [&](const std::string& key) {
        auto names = masks[g.at("id").get<std::string>()];
        names.erase(key);
        names.insert(outer.begin(), outer.end());
        return names;
      };
      if (g.contains("values"))
        for (auto& [key, v] : g["values"].items())
          if (!from.empty() && !rebind(v, local(key), from, to)) return false;
      if (g.contains("mask"))
        for (auto& m : g["mask"]) {
          const auto key = m.at("name").get<std::string>();
          if (g.contains("values") && g["values"].contains(key)) continue;
          if (!from.empty() && !rebind(m, local(key), from, to, true)) return false;
        }
      const auto id = g.at("id").get<std::string>();
      auto& inputs = resolved[id];
      auto& mask = declarations.at(id);
      for (auto& m : mask) {
        const auto key = m.at("name").get<std::string>();
        if (!masks[id].contains(key)) continue;
        auto& value = g.contains("values") && g["values"].contains(key) ? g["values"][key] : m;
        if (!collect_names(value, inputs[key])) return false;
      }
      for (std::size_t pass = 0; pass < mask.size(); ++pass)
        for (const auto& m : mask) {
          const auto key = m.at("name").get<std::string>();
          if (inputs.contains(key)) inputs[key] = substitute(inputs.at(key), inputs, key);
        }
    }
  }
  for (auto& [owner_id, names] : uses) {
    for (auto id = owner_id; !id.empty(); id = groups.at(id)->value("parent", ""))
      names = substitute(names, resolved.at(id));
    globals.insert(names.begin(), names.end());
  }
  return true;
}

// Reconstruct the one permitted rename from the previous revision. An
// empty destination only checks for dangling uses after a deletion.
bool rename_variable(json& doc, const std::string& from, const std::string& to, const fs::path& root,
                     const fs::path& path) {
  if (doc.contains("variables"))
    for (auto& v : doc["variables"]) {
      if (v.at("name") == from) v["name"] = to;
      if (!rebind(v, {}, from, to)) return false;
    }
  if (doc.contains("variableOverrides"))
    for (auto& v : doc["variableOverrides"])
      if (!rebind(v, {}, from, to)) return false;

  Names inputs;
  return graph_inputs(doc.at("flow"), root, path, inputs, 0, from, to) && !inputs.contains(from);
}

bool valid_variables(const json& before, const json& after, const fs::path& root, const fs::path& path) {
  for (const auto& [key, _] : after.items())
    if (key != "flow" && key != "variables" && key != "variableOverrides") return false;
  if (after.contains("variableOverrides") && !after["variableOverrides"].is_object()) return false;
  const auto empty = json::array();
  const auto& old = before.contains("variables") ? before["variables"] : empty;
  const auto& vars = after.contains("variables") ? after["variables"] : empty;
  if (!old.is_array() || !vars.is_array()) return false;
  const auto& prev = before.at("flow");
  const auto& flow = after.at("flow");
  const bool same_groups = prev.contains("groups") == flow.contains("groups") &&
                           (!prev.contains("groups") || prev["groups"] == flow["groups"]);
  if (old == vars) return same_groups;
  Names removed, names, added;
  for (const auto& v : old) {
    if (!v.contains("name") || !named(v["name"]) || !removed.insert(v["name"].get<std::string>()).second) return false;
  }
  for (const auto& v : vars) {
    if (!v.contains("name") || !named(v["name"]) || !named(v.value("type", json()))) return false;
    const auto name = v["name"].get<std::string>();
    if (!toolkit::valid_variable_name(name) || !names.insert(name).second) return false;
    if (!removed.erase(name)) added.insert(name);
  }
  if (!removed.empty() && !added.empty()) {
    if (removed.size() != 1 || added.size() != 1) return false;
    auto expected = before;
    return rename_variable(expected, *removed.begin(), *added.begin(), root, path) && expected == after;
  }
  if (!same_groups) return false;
  // A station can supply other names absent from the file.
  for (const auto& name : removed) {
    auto check = after;
    if (!rename_variable(check, name, "", root, path)) return false;
  }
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
  try {
    for (const auto& step : steps) {
      const auto& after = step.at("after");
      if (step.at("before") != *next || !after.contains("flow")) return reply(422);
      const auto& flow = after.at("flow");
      if (!valid(flow) || flow.value("flow", json()) != graph.value("flow", json())) return reply(422);
      if (!valid_variables(*next, after, root, path))
        return reply(
            422,
            {{"why",
              "Check the variable name, bindings and linked files. Update dependent mask values before renaming or removing a variable."}});
      next = &after;
    }
  } catch (const json::exception&) {
    return reply(422, {{"why", "Invalid live edit. Reopen the flow and check its bindings."}});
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
