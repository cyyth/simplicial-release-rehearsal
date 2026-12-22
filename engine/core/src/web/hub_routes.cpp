#include "page_server.hpp"
#include "live_flow.hpp"

#include <fcntl.h>
#ifdef _WIN32
#include <io.h>
#else
#include <unistd.h>
#endif

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <functional>
#include <fstream>
#include <iomanip>
#include <map>
#include <mutex>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <variant>
#include <vector>

#include <paperboat/pbr/results.hpp>

#include "paperboat/toolkit/installer.hpp"
#include "paperboat/toolkit/platform.hpp"
#include "paperboat/core/examples.hpp"
#include "paperboat/core/hubs.hpp"
#include "paperboat/core/process.hpp"
#include "paperboat/core/results.hpp"
#include "paperboat/core/said.hpp"
#include "paperboat/core/server.hpp"
#include "paperboat/core/station_manager.hpp"
#include "paperboat/core/subsystems.hpp"
#include "paperboat/core/workspace.hpp"
#include "paperboat/core/write_failure.hpp"

namespace paperboat::core::web {

namespace {

// The hubs for the page's File › Open and Save as (paperboat#16): GET /__paperboat/hubs, a hub's files
// (GET /__paperboat/hub/files?hub=<id>, with desktop entries from hubs::entries and filtered shared .pst metadata from
// hubs::stations), and one .psf in it (GET to read, POST
// to write: /__paperboat/hub/file?hub=<id>&path=<in the hub>). Only for this computer, and a write only from the
// page itself (its own header, which a cross-site form can't send). Nothing when `path` isn't a hub or station route.
// Ctrl+K's Open example: <name> (paperboat#72): GET /__paperboat/examples (`paperboat example list --app simplicial`,
// [] without the CLI) and POST /__paperboat/example/open?id=<id>[&to=<folder>] (`paperboat example open <id> --to`:
// in place, a new window; `to`, the page's folder, is where the example's banner copies it), and the banner's
// POST /__paperboat/example/copy?id=<id>&to=<folder> (`paperboat example copy <id> --to <folder> --open`, paperboat#75).
// An example of a package you don't have (paperboat#296): the list has it too (`--index`), open answers 409 with
// {error, install}, and POST /__paperboat/package/plan?package=<name> says what installing it would add.
// Screenshot and annotate's Save (the kit's): screenshots/<name>.webp, .png or .scene.toml in the hub or
// folder this window has open, and bytes that are that kind of file, at most kShotMax. The route writes them as it writes a flow, but never
// through a link (screenshots/x.png -> ../flow.psf would put an image over a flow).
constexpr std::size_t kShotMax = std::size_t{32} << 20;  // a 4K window as PNG is well under it
constexpr std::uintmax_t kSharedStationBytesMax = std::uintmax_t{8} << 30;

bool no_symlink_path(const fs::path& root, const std::string& rel) {
  const fs::path path = rel;
  if (path.empty() || path.is_absolute()) return false;
  std::error_code ec;
  fs::path at = root;
  for (const auto& part : path.lexically_normal()) {
    at /= part;
    const auto status = fs::symlink_status(at, ec);
    if (ec || fs::is_symlink(status)) return false;
  }
  return true;
}

bool screenshot_file(const std::string& rel, const std::string& body) {
  constexpr std::string_view dir = "screenshots/";
  if (!rel.starts_with(dir)) return false;
  const std::string name = rel.substr(dir.size());
  if (name.empty() || name.starts_with(".") || name.find_first_of("/\\") != std::string::npos) return false;
  if (name.ends_with(".png")) return body.starts_with(std::string_view("\x89PNG\r\n\x1a\n", 8));
  if (name.ends_with(".webp")) return body.size() >= 12 && body.starts_with("RIFF") && body.compare(8, 4, "WEBP") == 0;
  return name.ends_with(".scene.toml") && body.find('\0') == std::string::npos;
}

ix::HttpResponsePtr not_from_page() { return refuse(405, say("simplicial.msg.post-from-page", {{"what", ""}})); }
bool posted(const ix::HttpRequestPtr& request) { return request->method == "POST" && from_page(request); }

// Run › Manage runtimes…: the Launcher on its Runtimes page (paperboat#69); ?page=packages: Find in Packages…
ix::HttpResponsePtr launcher(const Ask& a) {
  if (!posted(a.request)) return not_from_page();
  const std::string on =
      query(a.request->uri, "page") == "packages" ? "toolkits" : "runtimes";  // the Launcher's Packages page
  const auto r = ProcessRunner::run_sync({a.cli, "launcher", "--page", on}, {}, {}, std::chrono::seconds(10));
  return r.ok() ? respond(200, "application/json", "{}")
                : refuse(502, say("simplicial.msg.paperboat-said",
                                  {{"why", r.stderr_text.empty() ? "can't run " + a.cli : r.stderr_text}}));
}

ix::HttpResponsePtr example_list(const Ask& a) {
  return respond(200, "application/json", hubs::examples(a.cli).dump());
}

ix::HttpResponsePtr example_open_or_copy(const Ask& a) {
  if (!posted(a.request)) return not_from_page();
  const std::string id = query(a.request->uri, "id"), to = query(a.request->uri, "to");
  const json r = a.path.ends_with("/open") ? hubs::open_example(a.cli, id, to) : hubs::copy_example(a.cli, id, to);
  if (r.contains("install"))
    return respond(409, "application/json", r.dump());  // a package you don't have: the page offers it
  return r.contains("error")
             ? refuse(502, say("simplicial.msg.paperboat-said", {{"why", r["error"].get<std::string>()}}))
             : respond(200, "application/json", r.dump());
}

// the block library's Subsystems shelf: the .pss files packages installed (subsystems.hpp), each with what it holds
ix::HttpResponsePtr subsystem_shelf(const Ask&) { return respond(200, "application/json", subsystems::shelf().dump()); }

ix::HttpResponsePtr hub_list(const Ask& a) { return respond(200, "application/json", hubs::list(a.cli).dump()); }

// the hub's other apps (paperboat-ui#129): the installed ones and the types each opens (`app list`, apps.toml
// `opens`), and what runs now (`session list`, Switch app…); [] without the CLI
ix::HttpResponsePtr hub_apps_or_sessions(const Ask& a) {
  if (a.gateway.active && !a.path.ends_with("/apps")) return refuse(403, say("simplicial.msg.not-here"));
  const auto r = ProcessRunner::run_sync({a.cli, a.path.ends_with("/apps") ? "app" : "session", "list", "--json"}, {},
                                         {}, std::chrono::seconds(10));
  const json list = r.ok() ? json::parse(r.stdout_text, nullptr, false) : json::array();
  if (!list.is_array()) return respond(200, "application/json", "[]");
  if (!a.gateway.active) return respond(200, "application/json", list.dump());
  // For shared-hub guests, expose only safe app descriptors without host paths.
  json safe = json::array();
  for (const auto& item : list) {
    if (!item.is_object()) continue;
    const std::string name = item.value("name", "");
    if (name != "malachite" && name != "simplicial") continue;
    // The CLI reports an installation record or null. Never send that record to a guest.
    const auto installed = item.find("installed");
    const bool present = installed != item.end() && (installed->is_object() || *installed == true);
    json row = {{"name", name}, {"label", item.value("label", name)}, {"installed", present}};
    if (item.contains("opens") && item["opens"].is_array()) row["opens"] = item["opens"];
    safe.push_back(std::move(row));
  }
  return respond(200, "application/json", safe.dump());
}

ix::HttpResponsePtr hub_files(const Ask& a) {
  if (a.gateway.active) {
    json visible = json::array();
    std::vector<fs::path> packages;
    std::map<std::string, json> station_by_path;
    std::map<std::string, std::string> station_warnings;
    std::error_code ec;
    for (const auto& entry : hubs::files(a.root)) {
      const std::string path = entry.value("path", "");
      if (!guest_path_allowed(a.root, path, false)) continue;
      visible.push_back(entry);
      if (entry.value("kind", "") != "file" || !path.ends_with(".pst")) continue;
      if (!no_symlink_path(a.root, path)) {
        station_warnings[path] = "Station package links aren't followed in shared hubs.";
        continue;
      }
      const auto at = hubs::inside(a.root, path);
      if (!at || at->extension() != ".pst") {
        station_warnings[path] = "Station package couldn't be read.";
        continue;
      }
      const auto status = fs::symlink_status(*at, ec);
      if (ec || fs::is_symlink(status) || !fs::is_regular_file(status)) {
        station_warnings[path] = "Station package couldn't be read.";
        ec.clear();
        continue;
      }
      const auto size = fs::file_size(*at, ec);
      if (ec || size > kSharedStationBytesMax) {
        station_warnings[path] = "Station package is too large to inspect in a shared hub.";
        ec.clear();
        continue;
      }
      packages.push_back(*at);
    }
    // Read every filtered, in-hub .pst path in one batch so listing order never hides a
    // later package. The desktop reader has a fixed timeout; oversized and unreadable files
    // get an explicit warning and don't reach it.
    const fs::path canonical_root = fs::weakly_canonical(a.root, ec);
    if (!ec) {
      for (const auto& station : hubs::stations(packages)) {
        if (station.name.empty() || station.sha256.size() != 64) continue;
        const fs::path canonical_package = fs::weakly_canonical(station.at, ec);
        if (ec) {
          ec.clear();
          continue;
        }
        const std::string path = canonical_package.lexically_relative(canonical_root).generic_string();
        if (path.empty() || path.starts_with("..")) continue;
        station_by_path[path] = {{"name", station.name}, {"version", station.version}, {"sha256", station.sha256}};
      }
    }
    // The same rows a desktop listing has (hubs::annotate): each file's modification time, and for a flow its header
    // and the package it resolves to. A shared hub looks nowhere but in its own visible packages.
    std::vector<hubs::StationInfo> in_hub;
    for (const auto& [path, station] : station_by_path)
      in_hub.push_back({fs::path(path),
                        station.at("name").get<std::string>(),
                        station.at("version").get<std::string>(),
                        station.at("sha256").get<std::string>(),
                        0,
                        {}});
    // Nothing else of this computer is looked at (no running host, no installed station), but the one station every
    // window has: the built-in Scratchpad, which a flow saved on it names. In a shared hub a header with no name at all
    // is the Scratchpad's too (the page reads it so: a flow a pre-fix session saved).
    hubs::Elsewhere built_in;
    built_in.installed.push_back({fs::path(), "scratchpad", "", "", 0, {}});
    built_in.installed.push_back({fs::path(), "", "", "", 0, {}});
    hubs::annotate(visible, a.root, in_hub, built_in);
    for (auto& entry : visible) {
      const std::string path = entry.value("path", "");
      if (entry.contains("station") || !path.ends_with(".pst")) continue;
      if (auto warning = station_warnings.find(path); warning != station_warnings.end())
        entry["warn"] = warning->second;
      else if (entry.value("kind", "") == "file")
        entry["warn"] = "Station package metadata couldn't be read within the shared listing limit.";
    }
    return respond(200, "application/json", visible.dump());
  }
  return respond(200, "application/json", hubs::entries(a.root, hubs::elsewhere()).dump());
}

// another app's page on this hub or folder: `paperboat app open <app> <root> --no-open`'s url, ending in "/"; the
// CLI's refusal as a 502 (else null). Never a window the CLI opens: the page morphs or opens one as the setting says
// (the kit's openInApp)
ix::HttpResponsePtr page_of(const Ask& a, const std::string& app, std::string& url) {
  const auto r = ProcessRunner::run_sync({a.cli, "app", "open", app, a.root.string(), "--no-open", "--json"}, {}, {},
                                         std::chrono::seconds(60));
  const json said = json::parse(r.stdout_text, nullptr, false);
  if (!r.ok() || !said.is_object() || !said.contains("url") || !said["url"].is_string())
    return refuse(502, say("simplicial.msg.paperboat-said",
                           {{"why", said.is_object() && said.contains("error") && said["error"].is_string()
                                        ? said["error"].get<std::string>()
                                        : "can't open " + app}}));
  url = said["url"].get<std::string>();
  if (url.empty() || url.back() != '/') url += '/';
  return nullptr;
}

// POST: Open in Malachite (the well's menu): Malachite's page on this hub, for the page to go to (QA of Morph mode, B3:
// it opened a second window and server, whatever the setting said)
ix::HttpResponsePtr hub_malachite(const Ask& a) {
  if (!posted(a.request)) return not_from_page();
  if (a.gateway.active) {
    if (a.gateway.hub_base.empty()) return refuse(403, say("simplicial.msg.not-here"));
    return respond(200, "application/json", json{{"url", a.gateway.hub_base + "/malachite/"}}.dump());
  }
  std::string url;
  if (auto refused = page_of(a, "malachite", url)) return refused;
  return respond(200, "application/json", json{{"url", url}}.dump());
}

// POST /__paperboat/hub/open?hub=|folder=&path=<in it>&app=<name>: another app's page on this hub or folder, at that
// file (`paperboat app open <app> <root> --no-open`, `?open=<path>`): a file the hub tree picks that the app opens
ix::HttpResponsePtr hub_open(const Ask& a) {
  if (!posted(a.request)) return not_from_page();
  const std::string app = query(a.request->uri, "app"), rel = query(a.request->uri, "path");
  const bool named = !app.empty() && std::all_of(app.begin(), app.end(), [](char c) {
    return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-';
  });
  if (a.gateway.active && !guest_path_allowed(a.root, rel, false))
    return refuse(403, say("simplicial.msg.not-this-folder"));
  std::error_code ec;
  const auto at = hubs::inside(a.root, rel);
  if (!named || !at || !fs::is_regular_file(*at, ec))
    return refuse(400, say("simplicial.msg.request", {{"why", "an app and a file in the hub or folder"}}));
  std::string url;
  if (a.gateway.active) {
    if (a.gateway.hub_base.empty() || (app != "malachite" && app != "simplicial"))
      return refuse(403, say("simplicial.msg.not-here"));
    url = a.gateway.hub_base + "/" + app + "/";
  } else if (auto refused = page_of(a, app, url)) {
    return refused;
  }
  const std::string open = percent_encoded(at->lexically_relative(fs::weakly_canonical(a.root, ec)).generic_string());
  return respond(200, "application/json", json{{"url", url + "?open=" + open}}.dump());
}

// A preview never changes recent files. Only the page can read a visible file of its open workspace.
ix::HttpResponsePtr hub_preview(const Ask& a) {
  if (a.request->method != "GET" || !from_page(a.request)) return not_from_page();
  if (const fs::path open = opened_root(); open.empty() || canonical_or_normal(a.root) != open)
    return refuse(403, say("simplicial.msg.not-this-folder"));
  const std::string rel = query(a.request->uri, "path");
  if (a.gateway.active && !guest_path_allowed(a.root, rel, false))
    return refuse(403, say("simplicial.msg.not-this-folder"));
  const auto file = hubs::inside(a.root, rel);
  std::error_code ec;
  if (!file || !fs::is_regular_file(*file, ec) ||
      !hubs::inside(a.root, file->lexically_relative(canonical_or_normal(a.root)).generic_string()))
    return refuse(404, say("simplicial.msg.not-found"));
  // The kit reads at most 20 MiB for a picture. One extra byte tells it the file is too big.
  std::ifstream in(*file, std::ios::binary);
  if (!in) return refuse(404, say("simplicial.msg.not-found"));
  constexpr std::uintmax_t limit = 20 * 1024 * 1024 + 1;
  const auto size = fs::file_size(*file, ec);
  if (ec) return refuse(404, say("simplicial.msg.not-found"));
  std::string bytes(std::min(size, limit), '\0');
  if (!in.read(bytes.data(), static_cast<std::streamsize>(bytes.size())))
    return refuse(404, say("simplicial.msg.not-found"));
  return respond(200, "application/octet-stream", bytes);
}

// GET or POST /__paperboat/hub/file?hub=|folder=&path=: a flow or subsystem file to read or write, or a screenshot to
// write
ix::HttpResponsePtr hub_file(const Ask& a) {
  const auto& request = a.request;
  const fs::path& root = a.root;
  std::error_code ec;
  const std::string rel = query(request->uri, "path");
  if (a.gateway.active && !guest_path_allowed(root, rel, request->method == "POST"))
    return refuse(403, say("simplicial.msg.not-this-folder"));
  const auto file = hubs::inside(root, rel);
  // a screenshot Save writes (only a write: what it writes isn't a file Simplicial opens or remembers)
  const bool shot = request->method == "POST" && screenshot_file(rel, request->body);
  if (!file ||
      (!shot && file->extension() != ".psf" && file->extension() != ".pss"))  // a flow, or a subsystem file (#235)
    return refuse(400, say("simplicial.msg.not-a-flow-file"));
  if (shot && request->body.size() > kShotMax)
    return refuse(413, say("simplicial.msg.bad-request", {{"why", "a screenshot is at most 32 MiB"}}));
  if (shot && fs::is_symlink(fs::symlink_status(root / rel, ec)))
    return refuse(400, say("simplicial.msg.bad-request", {{"why", "a screenshot isn't written through a link"}}));
  const std::string hub = query(request->uri, "folder").empty() ? query(request->uri, "hub") : "";
  if (request->method == "GET") {
    std::ifstream in(*file, std::ios::binary);
    if (!in) return refuse(404, say("simplicial.msg.not-found"));
    std::stringstream body;
    body << in.rdbuf();
    if (!a.gateway.active) workspace::remember("file", *file, hub);
    return respond(200, "application/json", body.str());
  }
  if (request->method != "POST" || !from_page(request))
    return refuse(405, say("simplicial.msg.post-from-page", {{"what", " writes a file"}}));
  // only into the folder or hub this window has open (simplicial#435): `folder=` or `hub=` is that place, by any name
  // (a link to it too), never another one, one inside it or around it; the path stays in it (hubs::inside)
  if (const fs::path open = opened_root(); open.empty() || canonical_or_normal(root) != open)
    return refuse(403, say("simplicial.msg.not-this-folder"));
  if (examples::inside(*file))  // read-only (paperboat#75): the banner's Copy makes one to change
    return refuse(403, say("simplicial.msg.example-read-only", {{"name", file->filename().string()}}));
  std::lock_guard writer(file_writer);
  if (editing_live(*file))
    return refuse(409, say("simplicial.msg.bad-request",
                           {{"why", "This flow is being edited live. Save a copy or join the live flow."}}));
  // A legacy linked draft may have only the visible fields. It can be
  // rescued under a new name but must never replace a complete file.
  if (file->extension() == ".psf" && query(request->uri, "create") == "1" && (fs::exists(*file, ec) || ec))
    return refuse(409, say("simplicial.msg.bad-request",
                           {{"why", "This draft may be missing file details. Save a copy under a new name."}}));
  // A window that opened the file before a live session must not
  // overwrite that session's work even after its last editor leaves.
  if (!hub.empty() && file->extension() == ".psf" && query(request->uri, "compare") == "1") {
    const auto body = json::parse(request->body);
    std::ifstream in(*file, std::ios::binary);
    if (!in || json::parse(in, nullptr, false) != body.at("before"))
      return refuse(
          409, say("simplicial.msg.bad-request", {{"why", "This flow changed on disk. Save a copy or reopen it."}}));
    if (auto failure = write_file(*file, body.at("text").get<std::string>())) return failure;
  } else if (auto failure = write_file(*file, request->body)) return failure;
  if (!shot && !a.gateway.active) workspace::remember("file", *file, hub);
  return respond(200, "application/json", "{}");
}

/** The bytes of the files in `folder`. */
std::uintmax_t size_of(const fs::path& folder) {
  std::error_code ec;
  std::uintmax_t bytes = 0;
  for (const auto& e : fs::recursive_directory_iterator(folder, ec))
    if (e.is_regular_file(ec)) bytes += e.file_size(ec);
  return bytes;
}

/** Whether a results file holds a sample: a value beside the time in a row of any table. A row alone is none: a table
 *  that another monitor, left out, was on keeps that one's rows, this one's cells in them empty. */
bool has_samples(const fs::path& results) {
  const auto r = paperboat::pbr::Results::open(results);
  return std::ranges::any_of(r.tables, [&](const auto* table) {
    auto rows = r.rows(table->string_or("id"));
    std::vector<paperboat::pbr::Datum> row;
    while (rows.next(row))
      for (std::size_t i = 0; i < row.size(); ++i)
        if (rows.ids()[i] != "t" && !std::holds_alternative<std::monostate>(row[i])) return true;
    return false;
  });
}

/** A time as the dialog writes it: 3, 0.8. */
std::string number(double x) {
  std::ostringstream out;
  out << std::setprecision(12) << x;
  return out.str();
}

// POST /__paperboat/results/save?hub=|folder=&path=<a .pbr in it>: Save results… (the results format's stage 11): a run's
// results as the engine kept them (results_spool_dir(), the last few runs), every sample, nothing thinned. The body:
// {run (the spool's name: run.finished's results.spool), monitors (the monitors kept, by node; absent: every one),
// range ([from, to] in s; absent: the whole run), parameters (false: the flow's variables and the station's props left
// out of parameters.csv), replace (true: a file already there is written over; absent or false: 409, the file as it
// was)}. A range with no sample in it is refused (400). Only into the folder or hub this window has open, never an example's, never a read-only file (403, even told
// to replace); written beside the file, then renamed onto it, so a sync client never sees half of it.
ix::HttpResponsePtr results_save(const Ask& a) {
  if (!posted(a.request)) return not_from_page();
  const std::string rel = query(a.request->uri, "path");
  const auto file = hubs::inside(a.root, rel);
  if (!file || file->extension() != ".pbr" || file->filename().string().starts_with("."))
    return refuse(400, say("simplicial.msg.not-a-results-file"));
  if (const fs::path open = opened_root(); open.empty() || canonical_or_normal(a.root) != open)
    return refuse(403, say("simplicial.msg.not-this-folder"));
  if (examples::inside(*file))
    return refuse(403, say("simplicial.msg.example-read-only", {{"name", file->filename().string()}}));
  const json body = json::parse(a.request->body, nullptr, false);
  const json run = body.is_object() ? body.value("run", json()) : json();
  const std::string spool_name = run.is_string() ? run.get<std::string>() : "";
  if (spool_name.empty() || spool_name.starts_with(".") || !spool_name.ends_with(".pbr") ||
      spool_name.find_first_of("/\\") != std::string::npos)
    return refuse(400, say("simplicial.msg.bad-request", {{"why", "Save results names a run's results by its name"}}));
  std::error_code ec;
  const fs::path spool = results_spool_dir() / spool_name;
  if (!fs::is_directory(spool, ec)) return refuse(404, say("simplicial.msg.results-gone"));
  // a file already there: never a read-only one, and one that is writable only when the page says to replace it. Asked
  // again just before the rename, as the file can appear while the results are written.
  const bool replace = body.value("replace", json(false)) == json(true);
  const auto taken = [&]() -> ix::HttpResponsePtr {
    std::error_code why;
    if (!fs::exists(fs::symlink_status(*file, why))) return nullptr;
    if (read_only(*file)) return refuse(403, say("simplicial.msg.file-read-only", {{"name", rel}}));
    if (!replace) return refuse(409, say("simplicial.msg.results-exists", {{"name", rel}}));
    return nullptr;
  };
  if (const auto refusal = taken()) return refusal;
  paperboat::pbr::ResultsSubset subset;
  // a short name beside the file, not its own name with more: a file of 247 to 255 bytes could not be written (#574)
  const fs::path writing =
      file->parent_path() / ("." + std::to_string(std::hash<std::string>{}(file->filename().string())) + ".zipping");
  try {
    if (const json monitors = body.value("monitors", json()); monitors.is_array()) {
      std::vector<std::string> kept;
      for (const auto* s : paperboat::pbr::Results::open(spool).signals) {
        const std::string id = s->string_or("id");
        for (const auto& m : monitors)
          if (m.is_string() && (id == m.get<std::string>() || id.starts_with(m.get<std::string>() + "."))) {
            kept.push_back(id);
            break;
          }
      }
      subset.signals = std::move(kept);
    }
    if (const json range = body.value("range", json());
        range.is_array() && range.size() == 2 && range[0].is_number() && range[1].is_number())
      subset.range = std::pair{range[0].get<double>(), range[1].get<double>()};
    if (body.value("parameters", json(true)) == json(false)) subset.drop_parameters = {"variable", "prop"};
    if (const std::error_code made = make_folders(file->parent_path())) return refuse(500, cant_write(rel, made));
    fs::remove(writing, ec);  // a link or a half file left at the temporary name goes
    if (!subset.signals && !subset.range && subset.drop_parameters.empty())  // all of it: the spool zipped as it is
      paperboat::pbr::zip_folder(spool, writing);
    else paperboat::pbr::subset_results(spool, writing, subset);
    auto refusal = taken();
    if (!refusal && subset.range && !has_samples(writing))
      refusal = refuse(400, say("simplicial.msg.results-no-samples",
                                {{"from", number(subset.range->first)}, {"to", number(subset.range->second)}}));
    if (refusal) {
      fs::remove(writing, ec);
      return refusal;
    }
    keep_mode(*file, writing);
    fs::rename(writing, *file);
  } catch (const std::exception& e) {
    // never the library's words: they name the temporary file, which is no place of the user's
    const auto* told = dynamic_cast<const fs::filesystem_error*>(&e);
    const Said why = cant_write(rel, told ? told->code() : why_not_written(file->parent_path(), size_of(spool)));
    fs::remove(writing, ec);
    return refuse(500, why);
  }
  return respond(200, "application/json", json{{"path", rel}}.dump());
}

ix::HttpResponsePtr not_found(const Ask&) { return refuse(404, say("simplicial.msg.not-found")); }

}  // namespace

static bool sync_file(const fs::path& path) {
#ifdef _WIN32
  const int fd = ::_wopen(path.c_str(), _O_RDWR | _O_BINARY);
  if (fd < 0) return false;
  const bool ok = ::_commit(fd) == 0;
  ::_close(fd);
#else
  const int fd = ::open(path.c_str(), O_RDONLY);
  if (fd < 0) return false;
  const bool ok = ::fsync(fd) == 0;
  ::close(fd);
#endif
  return ok;
}

ix::HttpResponsePtr write_file(const fs::path& file, const std::string& bytes, const std::function<bool()>& unchanged) {
  std::error_code ec;
  const std::string name = file.filename().string();
  if (read_only(file)) return refuse(403, say("simplicial.msg.file-read-only", {{"name", name}}));
  // to a temp file, then renamed: a sync client never sees half a file
  if (const std::error_code made = make_folders(file.parent_path())) return refuse(500, cant_write(name, made));
  const fs::path tmp = file.string() + ".saving";
  fs::remove(tmp, ec);  // a link left at the temporary name goes, never written through
  {
    std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
    keep_mode(file, tmp);  // before the bytes go in: what only its owner reads is never open to others
    out << bytes;
    out.close();  // what it still held goes to the disk: a full one is known only now, before the file is replaced
    if (!out) {
      const Said why = cant_write(name, why_not_written(file.parent_path(), bytes.size()));
      fs::remove(tmp, ec);
      return refuse(500, why);
    }
  }
  if (unchanged) {
    if (!sync_file(tmp)) {
      fs::remove(tmp, ec);
      return refuse(500, cant_write(name, std::make_error_code(std::errc::io_error)));
    }
    if (!unchanged() || read_only(file)) {
      fs::remove(tmp, ec);
      return respond(412, "application/json", "{}");
    }
  }
  fs::rename(tmp, file, ec);
  if (ec) {
    const Said why = cant_write(name, ec);
    fs::remove(tmp, ec);
    return refuse(500, why);
  }
#ifndef _WIN32
  if (unchanged && !sync_file(file.parent_path()))
    return refuse(500, cant_write(name, std::make_error_code(std::errc::io_error)));
#endif
  return nullptr;
}

std::vector<Route> hub_routes() {
  using enum Match;
  using enum Guard;
  const auto subject =
      [](ix::HttpResponsePtr (*route)(const std::string&, const ix::HttpRequestPtr&, const std::string&)) {
        return [route](const Ask& a) { return route(a.path, a.request, a.cli); };
      };
  return {
      {"/__paperboat/launcher", exact, here, launcher, false},
      {"/__paperboat/examples", exact, here, example_list, false},
      {"/__paperboat/example/open", exact, here, example_open_or_copy, false},
      {"/__paperboat/example/copy", exact, here, example_open_or_copy, false},
      {"/__paperboat/station/", prefix, here, subject(station_route), false},
      {"/__paperboat/package/", prefix, here, subject(package_route), false},
      {"/__paperboat/subsystems", exact, here, subsystem_shelf, false},
      {"/__paperboat/workspace", exact, here, workspace_route, true},
      {"/__paperboat/recent", exact, here, workspace_route, false},
      {"/__paperboat/settings", exact, here, workspace_route, false},
      {"/__paperboat/hubs", exact, here, hub_list, false},
      {"/__paperboat/hub/apps", exact, here, hub_apps_or_sessions, true},
      {"/__paperboat/hub/sessions", exact, here, hub_apps_or_sessions, false},
      {"/__paperboat/hub/files", exact, in_root, hub_files, true},
      {"/__paperboat/hub/malachite", exact, in_root, hub_malachite, true},
      {"/__paperboat/hub/open", exact, in_root, hub_open, true},
      {"/__paperboat/hub/preview", exact, in_root, hub_preview, true},
      {"/__paperboat/hub/presence", exact, in_root, hub_presence, true},
      {"/__paperboat/hub/live", exact, in_root, live_flow, true},
      {"/__paperboat/hub/file", exact, in_root, hub_file, true},
      {"/__paperboat/results/save", exact, in_root, results_save, false},
      {"/__paperboat/hub", prefix, in_root, not_found, false},
  };
}

}  // namespace paperboat::core::web
