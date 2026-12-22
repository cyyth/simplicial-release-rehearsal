#pragma once

// The hubs this machine knows (paperboat#16), for the page's File › Open and Save as. No Malachite, no hub:
// they come from `paperboat hub list --json`, Malachite's command; without it there are none. The page server
// (serve_files) lists a hub's files and reads and writes its .psf files through here.

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

namespace paperboat::core::hubs {

// `<cli> hub list --json` as it answers (each hub's id, name, path, place, shown, missing, conflicts), run with
// no shell and a timeout; [] when the command is missing, fails or says something else. A hub in an example
// (examples.hpp: Malachite once listed the ones it opened) is left out: the user's hubs only.
nlohmann::json known(const std::string& cli);

// Paperboat's examples for Simplicial (paperboat#72): `<cli> example list --app simplicial --index --json` as it answers
// ({id, app, kind, name, description, path}; one of a package you don't have, from the indexes: source "index",
// package, version, index, install, paperboat#296), the ones with an id and a name. A Paperboat without --index: its
// list without them. [] when the CLI is missing or fails (the app works without Paperboat).
nlohmann::json examples(const std::string& cli);

// `<cli> example open <id> [--to <to>] --json`: the example opened where it is, in a new window ({…, path, cache,
// session, url}); `to`, an absolute folder, is where its banner's Copy goes (paperboat#75). Or {error} (the CLI's,
// else what it said on stderr), with `install` ({package, version, command}) when it is in a package you don't have.
nlohmann::json open_example(const std::string& cli, const std::string& id, const std::string& to = {});

// What installing the package `name` would do (`<cli> package install <name> --dry-run --json`: {addons, …}), for the
// offer to install an example's package (paperboat#296); {error} when it can't say, or `name` is no package name.
nlohmann::json package_plan(const std::string& cli, const std::string& name);

// `<cli> example copy <id> --to <to> --open --json`: the example copied into `to` (an absolute folder) and the copy
// opened in a new window ({…, path (the copy), session}), or {error} as open_example's ("… is there already").
nlohmann::json copy_example(const std::string& cli, const std::string& id, const std::string& to);

// The known hubs as the page's picker shows them: {id, name, place, path (as the user reads it), missing?,
// conflicts? (how many), psf, pst (how many of Simplicial's files it holds)}.
nlohmann::json list(const std::string& cli);

// A hub's folders and files in tree order, folders first: [{path, kind: "folder" | "file"}], paths hub-relative
// with `/`. Dot entries (`.paperboat/` among them) and node_modules never.
nlohmann::json files(const std::filesystem::path& root);

// `rel` (hub-relative, `/`) as a path inside the hub `root`; nothing when it is empty, leaves the hub (`..`, a
// link out) or goes through a dot entry (`.paperboat/`).
std::optional<std::filesystem::path> inside(const std::filesystem::path& root, const std::string& rel);

// The hub-relative path (`/`) of `file` when it is a regular file in the hub or folder `root`, by the rules of inside()
// (never through a dot entry, or a link that leaves it); nothing otherwise: what a file named on the command line is,
// to the page that works in `root`.
std::optional<std::string> path_in(const std::filesystem::path& root, const std::filesystem::path& file);

// A .psf's header: its station {name, version?, sha256?, path?} (format 1), or {name} (format 0's "station":
// "cart-pole"); nothing when it isn't a flow file.
std::optional<nlohmann::json> header(const std::filesystem::path& psf);

// A station on disk: a .pst or a station folder, its station.toml's name and version (read in the zip for a .pst),
// and a .pst's sha256 (a folder, a station under development, has none). `port`: a running one's.
struct StationInfo {
  std::filesystem::path at;
  std::string name;
  std::string version;
  std::string sha256;
  int port = 0;
  // For a running host unpacked from a .pst: station folders are shared by same-stem exports.
  std::filesystem::path package_path;
};

// The stations at these paths (.pst files, station folders): the .pst read in one call of the packer
// (scripts/package_station.py info); one that can't be read is left out.
std::vector<StationInfo> stations(const std::vector<std::filesystem::path>& at);

// Where a flow's station may be outside its hub: the installed ones (the user's stations) and the
// running ones (their `hello` name and port).
struct Elsewhere {
  std::vector<StationInfo> installed;
  std::vector<StationInfo> running;
};
// This computer's.
Elsewhere elsewhere();

// `rows` (files()'s rows, in place) with what the page lists them by: every file's `mtime` (when it was last written,
// seconds since 1970); a .pst's and a station folder's `station` {name, version, sha256?} (from `in_hub`); a .psf's
// `station` {name, version?, sha256?, path?} (its header), its `parent` (the hub path of the .pst or folder it
// resolves to; null when its station is found nowhere, absent when it is found outside the hub) and, when null,
// `warn` ("pump-rig 0.1.0 not found"). `in_hub`: the hub's stations, hub-relative paths; `outside`: where else a
// flow's station may be (a shared hub looks nowhere but in the hub, and for the built-in Scratchpad).
void annotate(nlohmann::json& rows, const std::filesystem::path& root, const std::vector<StationInfo>& in_hub,
              const Elsewhere& outside);

// A hub's files as files() gives them, annotated (annotate) with the hub's own stations and this computer's.
nlohmann::json entries(const std::filesystem::path& root, const Elsewhere& outside);

// Finding a flow's station (plans/2026-11-26_12-55_psf_pst_rework.md): the flow's `path` (relative to `psf`, in
// the hub `root`), the hub, the installed stations, the running ones, by name (the exact version first, then the
// newest). `root` may be empty (no hub), and `psf` too (by name only). {found: {where: "path" | "workspace" |
// "installed" | "running", path, name, version, sha256?, port?}} or {missing: {name, version?}, looked: [...]}.
nlohmann::json find(const std::filesystem::path& root, const std::string& psf, const std::string& name,
                    const std::string& version, const Elsewhere& outside);

// Whether version `a` is newer than `b`, part by part ("0.10.0" > "0.9.2").
bool newer(const std::string& a, const std::string& b);

}  // namespace paperboat::core::hubs
