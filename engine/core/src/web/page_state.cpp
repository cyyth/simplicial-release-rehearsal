#include "page_server.hpp"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include <toml++/toml.hpp>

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

// The folders hub.toml names as a hub's own packages, which a guest changes nothing in (Malachite's rule, the same
// for every guest of a hub: shareRoutes.ts `ownPackages`): every path it names, as it is written and where a link leads.
struct Packages {
  // hub.toml is there and can't be read or isn't TOML: any folder might be one of them, so no guest writes anywhere
  bool unknown = false;
  std::vector<std::string> folders;  // hub-relative, lower case, as written and as a link leads
};

// Every string that a key naming a path holds in `node` and below, whatever it is in (a table of any depth, an inline
// table, a table of an array of tables, a dotted or a quoted key: all of them are tables, or keys of tables, once read
// as TOML; `path = { dir = "…" }` names `dir`'s folder too).
void named_paths(const toml::node& node, std::vector<std::string>& out, bool named = false) {
  if (const auto* text = node.as_string()) {
    if (named) out.push_back(text->get());
  } else if (const auto* table = node.as_table()) {
    for (const auto& [key, child] : *table)  // under a key that names a path, every string below it does too
      named_paths(child, out, named || lower_ascii(std::string(key.str())).find("path") != std::string::npos);
  } else if (const auto* list = node.as_array()) {
    for (const auto& child : *list) named_paths(child, out, named);
  }
}

// hub.toml, the hub's own settings (and which packages are its own: `[packages]`).
fs::path hub_toml(const fs::path& root) { return root / ".paperboat" / "hub.toml"; }

// A folder named by `at` as a key under `base`: hub-relative, lower case, "/" between its parts and none at the end,
// no empty or "." part and ".." resolved (the lexical forms `ghost/pkg/`, `./ghost//pkg/.` and `ghost/x/../pkg` are one
// folder); "" for the hub itself; none when it leaves the hub (it names nothing in it).
std::optional<std::string> folder_key(const fs::path& at, const fs::path& base) {
  const fs::path rel = at.lexically_normal().lexically_relative(base);
  std::string key = rel.generic_string();
  while (!key.empty() && key.back() == '/') key.pop_back();
  if (rel.empty() || key == ".." || key.starts_with("../")) return std::nullopt;
  return key == "." ? std::string() : lower_ascii(key);
}

Packages declared_packages(const fs::path& root) {
  Packages found;
  const fs::path file = hub_toml(root);
  std::error_code ec;
  // not there at all (a link is there, though it lead nowhere): no settings, no declarations
  if (fs::symlink_status(file, ec).type() == fs::file_type::not_found) return found;
  const auto fail = [&] {
    found.unknown = true;
    return found;
  };
  ec.clear();
  const auto status = fs::status(file, ec);  // follows a link: one that leads nowhere, or to a folder, can't be read
  if (ec || !fs::is_regular_file(status)) return fail();
  std::ifstream in(file, std::ios::binary);
  if (!in) return fail();
  std::stringstream text;
  text << in.rdbuf();
  if (in.bad()) return fail();
  std::vector<std::string> paths;
  try {
    named_paths(toml::parse(text.str()), paths);
  } catch (...) {  // toml::parse_error, or anything else that stops it reading: not known is not none
    return fail();
  }
  const fs::path base = canonical_or_normal(root);
  for (const std::string& declared : paths) {
    if (declared.empty()) continue;  // no path written: none named
    const fs::path abs = (root / declared).lexically_normal();
    // as it is written and where a link leads (the folder need not be there: both are then the written one)
    for (const auto& folder : {folder_key(abs, root.lexically_normal()), folder_key(canonical_or_normal(abs), base)})
      if (folder) found.folders.push_back(*folder);
  }
  return found;
}

// Whether `rel` is in `packages/` or in a folder hub.toml names as a package.
bool in_packages(const Packages& declared, const fs::path& rel) {
  const std::string rel_low = lower_ascii(rel.generic_string());
  if (under_dir(rel_low, "packages") || declared.unknown) return true;
  return std::ranges::any_of(declared.folders,
                             [&](const std::string& dir) { return dir.empty() || under_dir(rel_low, dir); });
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
  const Packages declared = write ? declared_packages(root) : Packages{};
  std::error_code ec;
  fs::path walk = root;
  for (const auto& part : norm) {
    walk /= part;
    if (fs::is_symlink(fs::symlink_status(walk, ec))) {
      const fs::path target = canonical_or_normal(walk).lexically_relative(base);
      if (target.empty() || has_hidden_segment(target)) return false;
      if (write && in_packages(declared, target)) return false;
    }
  }
  if (write && (in_packages(declared, norm) || in_packages(declared, real_rel))) return false;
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
