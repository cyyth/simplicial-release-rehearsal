#include "page_server.hpp"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <regex>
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

// What a .pss needs (paperboat#259, P7, #282), for the kit's NeedsNotice: POST /__paperboat/package/check with the needs
// as its body (`paperboat package check --needs <json> --json`, a row per need: the CLI holds the one version rule), and
// POST /__paperboat/package/install?package=&version= (`paperboat package install <package>@<version>`, from the page
// only; PAPERBOAT_FROM, which bin/simplicial sets, tells the bell and the other apps it came from Simplicial). A refusal
// is the CLI's own words.
//
// An install goes on in the background, as a station's start does (review of #323): a build can take minutes, and a
// request held that long would hold one of the server's few threads. POST answers 202 {id} at once (the same id while
// that package@version is still being installed: one CLI, not two); GET /__paperboat/package/install?id= says how it
// goes, {state: working|done|failed, line (the CLI's latest), error (its words, when it failed)}, and the page waits on
// it. The last 32 are kept; one stops after 30 minutes, as before.
struct PackageJob {
  std::string package, version, state = "working", line, error;
  int installed = -1;  // how many add-ons it put in, from its --json answer (a made package's install); -1: not said
};

std::mutex package_jobs_lock;

std::map<int, PackageJob> package_jobs;

int package_jobs_next = 1;

// The folders this server's `package make` wrote (simplicial#343): Install it for me now and Save as .pbpkg… take only
// these, so the page installs or packs nothing but what it just made from its own files. Kept by their canonical path,
// so the same folder named another way (a symlink, `..`) still counts.
std::mutex made_folders_lock;

std::set<fs::path> made_folders;

json job_json(const PackageJob& j) {
  json out = {{"package", j.package}, {"version", j.version}, {"state", j.state}, {"line", j.line}, {"error", j.error}};
  if (j.installed >= 0)
    out["installed"] = j.installed;  // for the made toast: what it put in, never the dry run's count
  return out;
}

// The CLI's --json answer at the end of its stdout, on one line or pretty-printed over many (its first line at the margin,
// { or [). Discarded when there is none.
json json_at_end(const std::vector<std::string>& lines) {
  for (std::size_t i = lines.size(); i-- > 0;) {
    if (lines[i].empty() || (lines[i][0] != '{' && lines[i][0] != '[')) continue;
    std::string text;
    for (std::size_t k = i; k < lines.size(); ++k) text += lines[k] + "\n";
    if (json j = json::parse(text, nullptr, false); !j.is_discarded()) return j;
  }
  return json(json::value_t::discarded);
}

// One install in the background: `name`@`version` from where packages are found, or a made package's folder (`name`
// the folder, no version: `package install --from <folder>`, with `--hub` when it was made in the hub).
int start_package_install(const std::string& cli, const std::string& name, const std::string& version,
                          const std::string& hub = "") {
  std::vector<std::string> argv = {cli, "package", "install"};
  if (version.empty()) argv.insert(argv.end(), {"--from", name});
  else argv.push_back(name + "@" + version);
  if (!hub.empty()) argv.insert(argv.end(), {"--hub", hub});
  if (version.empty()) argv.push_back("--json");  // a made package's: its answer says what it put in
  std::lock_guard lock(package_jobs_lock);
  for (const auto& [id, j] : package_jobs)
    if (j.package == name && j.version == version && j.state == "working") return id;
  const int id = package_jobs_next++;
  package_jobs[id] = PackageJob{name, version, "working", "", ""};
  while (package_jobs.size() > 32) package_jobs.erase(package_jobs.begin());
  std::thread([argv, id]() {
    const std::string& program = argv.front();
    const auto set = [&](auto&& change) {
      std::lock_guard l(package_jobs_lock);
      if (const auto it = package_jobs.find(id); it != package_jobs.end()) change(it->second);
    };
    std::string said;  // its stderr: a refusal's words
    std::vector<std::string> out;  // its stdout: with --json, its answer at the end
    // nothing it throws may leave the thread: that ends the page server
    try {
      std::stop_source stop;
      std::jthread watch([&stop](std::stop_token done) {  // the 30 minutes run_sync gave it
        std::mutex m;
        std::condition_variable_any cv;
        std::unique_lock l(m);
        if (!cv.wait_for(l, done, std::chrono::minutes(30), [] { return false; }) && !done.stop_requested())
          stop.request_stop();
      });
      const int code = ProcessRunner::run_stream(
          argv, {}, {},
          [&](std::string_view stream, std::string_view text) {
            std::string t(text);
            while (!t.empty() && (t.back() == '\r' || t.back() == '\n' || t.back() == ' ')) t.pop_back();
            if (t.empty()) return;
            if (stream == "stderr" && said.size() < 16384) said += t + "\n";
            if (stream == "stdout" && out.size() < 4096)
              for (std::size_t at = 0, nl; at <= t.size(); at = nl + 1) {  // a chunk may hold several lines
                nl = t.find('\n', at);
                if (nl == std::string::npos) nl = t.size();
                out.push_back(t.substr(at, nl - at));
              }
            // its --json answer is read whole at the end, never shown as its latest line
            if (stream == "stdout" &&
                (t.front() == '{' || t.front() == '}' || t.front() == '[' || t.front() == ']' || t.front() == ' '))
              return;
            set([&](PackageJob& j) { j.line = t; });
          },
          stop.get_token(), /*background=*/true);
      const bool late = stop.stop_requested();
      watch.request_stop();
      const json answer = json_at_end(out);
      set([&](PackageJob& j) {
        if (answer.is_object() && answer.contains("installed") && answer["installed"].is_array())
          j.installed = static_cast<int>(answer["installed"].size());
        if (code == 0 && !late) return void(j.state = "done");
        j.state = "failed";
        j.error = late           ? "paperboat package install: no answer in 30 minutes"
                  : said.empty() ? "can't run " + program
                                 : said;
      });
    } catch (const std::exception& e) {
      set([&](PackageJob& j) { j.state = "failed", j.error = std::string("the install stopped: ") + e.what(); });
    }
  }).detach();
  return id;
}

}  // namespace

ix::HttpResponsePtr package_route(const std::string& path, const ix::HttpRequestPtr& request, const std::string& cli) {
  if (path == "/__paperboat/package/install" && request->method == "GET") {
    const std::string id = query(request->uri, "id");
    if (id.empty() || id.size() > 9 || id.find_first_not_of("0123456789") != std::string::npos)
      return refuse(400, say("simplicial.msg.request", {{"why", "which install? ?id="}}));
    std::lock_guard lock(package_jobs_lock);
    const auto it = package_jobs.find(std::stoi(id));
    if (it == package_jobs.end()) return refuse(404, say("simplicial.msg.request", {{"why", "no such install"}}));
    return respond(200, "application/json", job_json(it->second).dump());
  }
  if (request->method != "POST" || !from_page(request))
    return refuse(405, say("simplicial.msg.post-from-page", {{"what", ""}}));
  std::error_code ec;
  const auto workspace = [] {  // the folder or hub the page works in: {root, hub (its folder when it is a hub's)}
    std::lock_guard lock(workspace_lock);
    const json w = current_workspace;
    const std::string root = w.is_object() ? w.value("root", "") : "";
    return std::pair{fs::path(root), w.is_object() && w.value("kind", "") == "hub" ? root : std::string()};
  };
  // a made package's folder, or where a .pbpkg goes: typed by the user (~ is home), never an option
  const auto folder = [](const std::string& typed) -> std::optional<fs::path> {
    if (typed.empty() || typed.front() == '-' || typed.size() > 4096) return std::nullopt;
    const fs::path p = workspace::typed(typed);
    return p.is_absolute() ? std::optional(p.lexically_normal()) : std::nullopt;
  };
  // a folder this server's make wrote, still a package's: its canonical path, which the CLI is given; else none
  const auto made = [&](const std::optional<fs::path>& p) -> std::optional<fs::path> {
    if (!p) return std::nullopt;
    const fs::path key = canonical_or_normal(*p);
    std::lock_guard lock(made_folders_lock);
    return made_folders.contains(key) && fs::is_regular_file(key / "paperboat-package.toml", ec) ? std::optional(key)
                                                                                                 : std::nullopt;
  };
  const auto cli_said = [&](const ProcessResult& r) {
    return refuse(502, say("simplicial.msg.paperboat-said",
                           {{"why", r.stderr_text.empty() ? "can't run " + cli : r.stderr_text}}));
  };
  if (path == "/__paperboat/package/make") {
    // {name, files: [paths in the folder or hub], dry?, to? (the folder it goes in; none in a hub: its packages/), license?}
    // A dry run also says `installed`: the package named so that you have already (`package list`'s row), or null.
    const json b = json::parse(request->body, nullptr, false);
    if (!b.is_object()) return refuse(400, say("simplicial.msg.request", {{"why", "a JSON object"}}));
    const std::string name = b.value("name", ""), license = b.value("license", ""), to = b.value("to", "");
    const bool dry = b.value("dry", false);
    static const std::regex kName("[a-z0-9][a-z0-9-]{0,63}"), kLicense("[A-Za-z0-9(][A-Za-z0-9.+() -]{0,127}");
    if (!std::regex_match(name, kName)) return refuse(400, say("simplicial.msg.package-name"));
    if (!license.empty() && !std::regex_match(license, kLicense)) return refuse(400, say("simplicial.msg.licence"));
    const auto [root, hub] = workspace();
    const json files = b.value("files", json::array());
    if (root.empty() || !files.is_array() || files.empty() || files.size() > 500)
      return refuse(400, say("simplicial.msg.request", {{"why", "which files of the folder?"}}));
    std::vector<std::string> argv = {cli, "package", "make", name};
    for (const auto& f : files) {
      const auto at = f.is_string() ? hubs::inside(root, f.get<std::string>()) : std::nullopt;
      if (!at || !fs::is_regular_file(*at, ec))
        return refuse(400,
                      say("simplicial.msg.not-in-folder", {{"path", f.is_string() ? f.get<std::string>() : f.dump()}}));
      argv.push_back(at->string());
    }
    if (dry) argv.push_back("--dry-run");
    if (!to.empty()) {
      const auto out = folder(to);
      if (!out) return refuse(400, say("simplicial.msg.request", {{"why", "where: a folder's full path"}}));
      argv.insert(argv.end(), {"--to", out->string()});
    } else if (!hub.empty()) {
      argv.insert(argv.end(), {"--hub", hub});
    } else if (!dry) {
      return refuse(400, say("simplicial.msg.request", {{"why", "where: the folder to make it in"}}));
    }
    if (!dry && !license.empty()) argv.insert(argv.end(), {"--license", license});
    argv.push_back("--json");
    const auto r = ProcessRunner::run_sync(argv, {}, {}, std::chrono::seconds(60));
    json out = r.ok() ? json::parse(r.stdout_text, nullptr, false) : json();
    if (!out.is_object()) return cli_said(r);
    if (out.contains("folder") &&
        out["folder"].is_string()) {  // as the user would type it: no `./`, no trailing slash (#356)
      fs::path at = fs::path(out["folder"].get<std::string>()).lexically_normal();
      if (!at.has_filename() && at.has_parent_path()) at = at.parent_path();
      out["folder"] = at.string();
    }
    if (!dry && out.contains("folder") && out["folder"].is_string()) {
      std::lock_guard lock(made_folders_lock);
      made_folders.insert(canonical_or_normal(out["folder"].get<std::string>()));
    }
    if (dry && !out.contains(
                   "installed")) {  // the name taken: the package of that name you have (`package list`'s row), for a
      // warning, never a refusal; the CLI says it itself since paperboat#375
      const auto have = ProcessRunner::run_sync({cli, "package", "list", "--json"}, {}, {}, std::chrono::seconds(20));
      const json rows = have.ok() ? json::parse(have.stdout_text, nullptr, false) : json();
      out["installed"] = nullptr;
      for (const auto& row : rows.is_array() ? rows : json::array())
        if (row.is_object() && row.value("name", "") == name) out["installed"] = row;
    }
    return respond(200, "application/json", out.dump());
  }
  if (path == "/__paperboat/package/pack") {  // Save as .pbpkg…: {folder (the made package), to}
    const json b = json::parse(request->body, nullptr, false);
    const auto from = made(b.is_object() ? folder(b.value("folder", "")) : std::nullopt),
               to = b.is_object() ? folder(b.value("to", "")) : std::nullopt;
    if (!from || !to)
      return refuse(400, say("simplicial.msg.request", {{"why", "which package made here, and where to?"}}));
    const auto r = ProcessRunner::run_sync({cli, "package", "pack", from->string(), "--to", to->string()}, {}, {},
                                           std::chrono::seconds(120));
    return r.ok() ? respond(200, "text/plain", r.stdout_text) : cli_said(r);
  }
  if (path == "/__paperboat/package/install" &&
      !query(request->uri, "from").empty()) {  // a package just made: from its folder
    const auto from = made(folder(query(request->uri, "from")));
    if (!from) return refuse(400, say("simplicial.msg.not-made-here"));
    const auto [root, hub] = workspace();
    const bool in_hub =
        !hub.empty() && from->string().starts_with((canonical_or_normal(hub) / "packages").string() + "/");
    return respond(202, "application/json",
                   json{{"id", start_package_install(cli, from->string(), "", in_hub ? hub : "")}}.dump());
  }
  if (path == "/__paperboat/package/plan") {  // the offer to install an example's package: what it adds (paperboat#296)
    const json r = hubs::package_plan(cli, query(request->uri, "package"));
    return r.contains("error")
               ? refuse(502, say("simplicial.msg.paperboat-said", {{"why", r["error"].get<std::string>()}}))
               : respond(200, "application/json", r.dump());
  }
  if (path == "/__paperboat/package/check") {
    const json needs = json::parse(request->body, nullptr, false);
    if (!needs.is_array()) return refuse(400, say("simplicial.msg.request", {{"why", "the needs: a JSON array"}}));
    const auto r = ProcessRunner::run_sync({cli, "package", "check", "--needs", needs.dump(), "--json"}, {}, {},
                                           std::chrono::seconds(60));
    const json rows = r.ok() ? json::parse(r.stdout_text, nullptr, false) : json();
    if (rows.is_array()) return respond(200, "application/json", rows.dump());
    return refuse(502, say("simplicial.msg.paperboat-said",
                           {{"why", r.stderr_text.empty() ? "can't run " + cli : r.stderr_text}}));
  }
  const std::string name = query(request->uri, "package"), version = query(request->uri, "version");
  const auto word = [](const std::string& w, const char* also) {
    return !w.empty() && w.front() != '-' && std::all_of(w.begin(), w.end(), [&](char c) {
      return std::isalnum(static_cast<unsigned char>(c)) || std::strchr(also, c);
    });
  };
  if (!word(name, "-_") || !word(version, ".-+"))
    return refuse(400, say("simplicial.msg.request", {{"why", "which package, at which version?"}}));
  return respond(202, "application/json", json{{"id", start_package_install(cli, name, version)}}.dump());
}

}  // namespace paperboat::core::web
