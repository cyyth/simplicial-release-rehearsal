// The page server (serve_files): Simplicial's page and its routes under /__paperboat/, for this computer only. What
// its route files share: the folder or hub the page works in, the paperboat CLI, and each subject's routes.

#pragma once

#include <filesystem>
#include <functional>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json.hpp>

#include "http.hpp"

namespace paperboat::core::web {

using json = nlohmann::json;

// What the page works in, switched at runtime (one per page server; plans/2026-11-26_11-05_one_file_workflow.md).
extern std::mutex workspace_lock;
extern json current_workspace;  // {kind, root, name, hub?} or null: no folder or hub open

std::string paperboat_cli();
fs::path hub_root(const std::string& cli, const std::string& id);
fs::path root_of(const std::string& cli, const std::string& uri);
fs::path canonical_or_normal(const fs::path& p);
fs::path opened_root();
bool guest_path_allowed(const fs::path& root, const std::string& rel, bool write);

// A request as its route gets it: `cli` for a route of this computer's own (Guard::here and in_root), `root` for one
// that works in a hub or folder (in_root), and `gateway` when proxied through Paperboat's shared-hub gateway.
struct Ask {
  const std::string& path;
  const ix::HttpRequestPtr& request;
  std::string cli;
  fs::path root;
  GatewayContext gateway;
};
enum class Match { exact, prefix };  // the path itself, or any path that starts with it
// What a request must be before its route sees it, beyond this computer's own (every request is): page, nothing more;
// here, from this computer's own address (refused with 403); in_root, that and in a hub or folder that is there
// (`hub=` or `folder=`, refused with 404).
enum class Guard { page, here, in_root };
struct Route {
  std::string_view path;
  Match match;
  Guard guard;
  std::function<ix::HttpResponsePtr(const Ask&)> answer;
  bool guest_allowed = false;  // default deny for shared-hub gateway sessions (paperboat#724)
};

// The answer of the first route in `table` that takes `path`, after its guard; nullptr when none takes it.
ix::HttpResponsePtr answer(const std::vector<Route>& table, const std::string& path, const ix::HttpRequestPtr& request,
                           const std::string& remote, const GatewayContext& gateway = {});

// The routes for hubs, folders, examples, packages and stations (hub_routes.cpp), and the subjects some of them hand
// on to, each with routes of its own under its path.
std::vector<Route> hub_routes();
ix::HttpResponsePtr station_route(const std::string& path, const ix::HttpRequestPtr& request, const std::string& cli);
ix::HttpResponsePtr package_route(const std::string& path, const ix::HttpRequestPtr& request, const std::string& cli);
ix::HttpResponsePtr workspace_route(const Ask& a);

}  // namespace paperboat::core::web
