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

// The hub `id` as Malachite's `hub list` names it: its folder, or empty.
fs::path hub_root(const std::string& cli, const std::string& id) {
  for (const auto& h : hubs::known(cli)) {
    if (!id.empty() && h.value("id", "") == id) return h.value("path", "");
  }
  return {};
}

// The workspace a route works in: `folder=<absolute path>` (a folder on this computer), else `hub=<id>` (Malachite's);
// empty when neither names one that is there.
fs::path root_of(const std::string& cli, const std::string& uri) {
  const std::string folder = query(uri, "folder");
  if (folder.empty()) return hub_root(cli, query(uri, "hub"));
  const fs::path p = folder;
  std::error_code ec;
  return p.is_absolute() && fs::is_directory(p, ec) ? p : fs::path{};
}

std::mutex workspace_lock;

json current_workspace = nullptr;  // {kind, root, name, hub?} or null: no folder or hub open

// The paperboat CLI (Malachite adds `hub`), or $PAPERBOAT_BIN (the platform's name for it; a stand-in in tests).
std::string paperboat_cli() {
  const char* env = std::getenv("PAPERBOAT_BIN");
  return env && *env ? env : "paperboat";
}

fs::path canonical_or_normal(const fs::path& p) {
  std::error_code ec;
  const fs::path c = fs::weakly_canonical(p, ec);
  return ec ? p.lexically_normal() : c;
}

// The folder or hub this window has open (the page's workspace), as its real path; empty with none open.
fs::path opened_root() {
  std::lock_guard lock(workspace_lock);
  const std::string root = current_workspace.is_object() ? current_workspace.value("root", "") : "";
  return root.empty() ? fs::path{} : canonical_or_normal(root);
}

namespace {

bool has_hidden_segment(const fs::path& p) {
  for (const auto& part : p) {
    const std::string s = part.string();
    if (s.empty() || s == "." || s == ".." || s[0] == '.') return true;
  }
  return false;
}

std::string lower_ascii(std::string s) {
  for (char& ch : s) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
  return s;
}

bool under_dir(const std::string& rel_low, const std::string& dir_low) {
  return !dir_low.empty() && (rel_low == dir_low || rel_low.starts_with(dir_low + "/"));
}

bool in_packages(const fs::path& root, const fs::path& rel) {
  const std::string rel_low = lower_ascii(rel.generic_string());
  if (under_dir(rel_low, "packages")) return true;
  // Also protect custom package paths declared in .malachite/hub.toml.
  std::ifstream in(root / ".malachite" / "hub.toml", std::ios::binary);
  if (!in) return false;
  std::string line;
  while (std::getline(in, line)) {
    const auto eq = line.find('=');
    if (eq == std::string::npos) continue;
    const auto key = lower_ascii(line.substr(0, eq));
    if (key.find("path") == std::string::npos) continue;
    const auto q1 = line.find_first_of("\"'", eq + 1);
    if (q1 == std::string::npos) continue;
    const auto q2 = line.find(line[q1], q1 + 1);
    if (q2 == std::string::npos || q2 <= q1 + 1) continue;
    const std::string declared = line.substr(q1 + 1, q2 - q1 - 1);
    const fs::path abs = (root / declared).lexically_normal();
    const fs::path base = canonical_or_normal(root);
    const fs::path r1 = abs.lexically_relative(root);
    const fs::path r2 = canonical_or_normal(abs).lexically_relative(base);
    if (!r1.empty() && *r1.begin() != ".." && under_dir(rel_low, lower_ascii(r1.generic_string()))) return true;
    if (!r2.empty() && *r2.begin() != ".." && under_dir(rel_low, lower_ascii(r2.generic_string()))) return true;
  }
  return false;
}

}  // namespace

bool guest_path_allowed(const fs::path& root, const std::string& rel, bool write) {
  if (rel.empty() || rel.find('\\') != std::string::npos) return false;
  const fs::path norm = fs::path(rel).lexically_normal();
  if (norm.is_absolute() || has_hidden_segment(norm)) return false;
  const auto at = hubs::inside(root, rel);
  if (!at) return false;
  const fs::path base = canonical_or_normal(root);
  const fs::path real_rel = canonical_or_normal(*at).lexically_relative(base);
  if (real_rel.empty() || has_hidden_segment(real_rel)) return false;
  if (examples::inside(*at)) return false;
  // Reject symlinks anywhere along the requested path that point outside or to a hidden/package path.
  std::error_code ec;
  fs::path walk = root;
  for (const auto& part : norm) {
    walk /= part;
    if (fs::is_symlink(fs::symlink_status(walk, ec))) {
      const fs::path target = canonical_or_normal(walk).lexically_relative(base);
      if (target.empty() || has_hidden_segment(target)) return false;
      if (write && in_packages(root, target)) return false;
    }
  }
  if (write && (in_packages(root, norm) || in_packages(root, real_rel))) return false;
  return true;
}

ix::HttpResponsePtr answer(const std::vector<Route>& table, const std::string& path, const ix::HttpRequestPtr& request,
                           const std::string& remote, const GatewayContext& gateway) {
  const auto route = std::find_if(table.begin(), table.end(), [&](const Route& r) {
    return r.match == Match::exact ? path == r.path : path.starts_with(r.path);
  });
  if (route == table.end()) return nullptr;
  if (gateway.active && !route->guest_allowed) return refuse(403, say("simplicial.msg.not-here"));
  Ask ask{path, request, {}, {}, gateway};
  if (route->guard != Guard::page) {
    if (!from_here(remote)) return refuse(403, say("simplicial.msg.hubs-here-only"));
    ask.cli = paperboat_cli();
  }
  if (route->guard == Guard::in_root) {
    if (gateway.active) {
      if (!query(request->uri, "folder").empty()) return refuse(403, say("simplicial.msg.not-this-folder"));
      const std::string requested_hub = query(request->uri, "hub");
      if (!requested_hub.empty() && requested_hub != gateway.hub_id)
        return refuse(403, say("simplicial.msg.not-this-folder"));
      std::lock_guard lock(workspace_lock);
      if (!current_workspace.is_object() || current_workspace.value("hub", "") != gateway.hub_id)
        return refuse(403, say("simplicial.msg.not-this-folder"));
      ask.root = canonical_or_normal(current_workspace.value("root", ""));
    } else {
      ask.root = root_of(ask.cli, request->uri);
    }
    std::error_code ec;
    if (ask.root.empty() || !fs::is_directory(ask.root, ec)) return refuse(404, say("simplicial.msg.no-hub-or-folder"));
  }
  return route->answer(ask);
}

}  // namespace paperboat::core::web
