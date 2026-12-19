#include "page_server.hpp"

#include <algorithm>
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

// GET /__paperboat/workspace: {workspace, home}. POST (from the page) {folder: path} | {hub: id} | {file: path} | {}:
// work in that folder (or the hub whose folder holds it), that hub, the folder or hub of that file ({workspace,
// path}: the file's path in it), or nothing (Close folder, Close hub). The store every app shares:
// GET /__paperboat/recent and /__paperboat/settings; POST {clear: true} and {theme} (from the page).
ix::HttpResponsePtr workspace_route(const Ask& a) {
  const std::string& path = a.path;
  const auto& request = a.request;
  const std::string& cli = a.cli;
  if (a.gateway.active) {
    if (path != "/__paperboat/workspace" || request->method != "GET")
      return refuse(403, say("simplicial.msg.not-here"));
    std::lock_guard lock(workspace_lock);
    if (!current_workspace.is_object() || current_workspace.value("hub", "") != a.gateway.hub_id)
      return refuse(403, say("simplicial.msg.not-this-folder"));
    const std::string name = a.gateway.hub_name.empty() ? current_workspace.value("name", "") : a.gateway.hub_name;
    json ws = {{"kind", "hub"}, {"root", name}, {"name", name}, {"hub", a.gateway.hub_id}};
    if (current_workspace.contains("example")) ws["example"] = current_workspace["example"];
    return respond(200, "application/json", json{{"workspace", std::move(ws)}, {"home", ""}}.dump());
  }
  const bool post = request->method == "POST";
  if (post && !from_page(request)) return refuse(405, say("simplicial.msg.post-from-page", {{"what", ""}}));
  const json body = post ? json::parse(request->body, nullptr, /*allow_exceptions=*/false) : json::object();
  if (post && !body.is_object()) return refuse(400, say("simplicial.msg.request", {{"why", "a JSON object"}}));
  if (path == "/__paperboat/recent") {
    if (post && body.value("clear", false)) workspace::forget();
    return respond(200, "application/json", workspace::recent().dump());
  }
  if (path == "/__paperboat/settings") {
    if (post) {  // a patch: `paperboat settings set` writes it, under the lock every app's writes share
      // on its stdin, piped: a patch of any size (an argument stops at 128 KiB, 32 K on Windows), no file of its own
      const auto r =
          ProcessRunner::run_sync({cli, "settings", "set", "--json"}, {}, {}, std::chrono::seconds(10), body.dump());
      if (r.timed_out) return refuse(504, say("simplicial.msg.settings-locked"));
      if (!r.ok()) {
        const json said = json::parse(r.stdout_text, nullptr, false);
        return refuse(502, say("simplicial.msg.paperboat-said",
                               {{"why", said.is_object() && said.contains("error") ? said["error"].get<std::string>()
                                        : r.stderr_text.empty()                    ? "can't run " + cli
                                                                                   : r.stderr_text}}));
      }
      return respond(200, "application/json", workspace::settings(cli).dump());
    }
    // ?after=<rev>: the page's live settings. Held while the file is the one it has (its rev, then its content: a hand
    // edit keeps the rev; read again only when its time or size moves), 25 s at most; then the file as it is
    std::string stamp = workspace::settings_stamp();
    json now = workspace::settings(cli);
    const std::string after = query(request->uri, "after");
    if (!after.empty() && std::to_string(now.value("rev", 0)) == after)
      for (int i = 0; i < 100; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(250));
        if (const std::string s = workspace::settings_stamp(); s != stamp) {
          stamp = s;
          if (const json next = workspace::settings(cli); next != now) {
            now = next;
            break;
          }
        }
      }
    return respond(200, "application/json", now.dump());
  }
  std::lock_guard lock(workspace_lock);
  json out = {{"home", workspace::typed("~").string()}};
  if (post) {
    std::error_code ec;
    if (body.contains("hub")) {
      const std::string id = body.value("hub", "");
      json h;
      for (const auto& k : hubs::known(cli)) {
        if (k.value("id", "") == id) h = k;
      }
      const fs::path root = h.is_object() ? fs::path(h.value("path", "")) : fs::path{};
      if (root.empty() || !fs::is_directory(root, ec)) return refuse(404, say("simplicial.msg.hub-gone"));
      current_workspace = {
          {"kind", "hub"}, {"root", root.string()}, {"name", h.value("name", root.filename().string())}, {"hub", id}};
    } else if (body.contains("folder") || body.contains("file")) {
      const bool file = body.contains("file");
      const fs::path at = workspace::typed(body.value(file ? "file" : "folder", ""));
      const fs::path dir = file ? at.parent_path() : at;
      if (at.empty() || !fs::is_directory(dir, ec)) return refuse(404, say("simplicial.msg.no-folder"));
      current_workspace = workspace::place_of(dir, hubs::known(cli));
      if (file)
        out["path"] = fs::weakly_canonical(at, ec)
                          .lexically_relative(current_workspace["root"].get<std::string>())
                          .generic_string();
    } else {
      current_workspace = nullptr;
    }
    if (current_workspace.is_object())
      workspace::remember(current_workspace["kind"], current_workspace["root"].get<std::string>(),
                          current_workspace.value("hub", ""));
  }
  out["workspace"] = current_workspace;
  return respond(200, "application/json", out.dump());
}

}  // namespace paperboat::core::web
