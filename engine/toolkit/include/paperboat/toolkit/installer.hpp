#pragma once

// Optional external toolkits: listed by paperboat (`paperboat toolkit list --json`, its index's toolkit packages,
// pb#256), else in the platform's toolkits.toml (toolkit_registry, kept for one release), and installed on demand into
// engine/toolkit/<name>. Stations may declare required toolkits in
// toolkit_requirements.toml (or import/use them in descriptor.toml).

#include <compare>
#include <filesystem>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "paperboat/toolkit/registry.hpp"

namespace paperboat::toolkit {

// One cmake build at a time in this process: two that touch the same build folder at once fail on
// each other's files. Hold this before configuring or building (the installer does, and so does
// every station build), so an install and a restart-triggered rebuild never overlap.
std::unique_lock<std::mutex> lock_build();

struct ToolkitEntry {
  std::string name;
  std::string repo;  // a suggested source; never required, never used at launch
  std::string description;
  bool optional = true;
  bool builtin = false;
  bool installed = false;
  bool required = false;
  std::string version;
  std::vector<std::string> versions;
  std::string default_version;
  std::vector<std::string> blocks;  // block types it provides, from toolkits.toml
  std::vector<std::string> needs;  // toolkits it requires built first, from toolkits.toml
  std::vector<std::string> packages;  // the built-in entry's packages (base, board, …), as registered
  std::map<std::string, std::string> commits;  // release tag -> its commit, from toolkits.toml's [toolkits.commits]
  std::string plugin;  // an installed one's host plugin: "wasm" (lib/<name>.plugin.wasm), "native" (a library), or none
};

struct ToolkitInspectBlock {
  std::string type;
  std::string label;
  std::string description;
};

struct ToolkitInspectInstrument {
  std::string type;
  std::string label;
  std::string instrument;
  std::string description;
};

struct ToolkitInspectResult {
  std::string name;
  bool builtin = false;
  bool installed = false;
  bool found = false;
  std::vector<ToolkitInspectBlock> station_blocks;
  std::vector<ToolkitInspectBlock> flow_blocks;
  std::vector<ToolkitInspectInstrument> board_instruments;
};

struct HostBuild {
  std::filesystem::path source_dir;
  std::filesystem::path build_dir;
  bool skip_rebuild = false;
};

struct ToolkitResult {
  bool ok = false;
  std::string message;
};

using ToolkitLog = std::function<void(std::string_view level, std::string_view text)>;

// Run a command (argv, no shell) in `cwd`, passing each output line to `log`. Returns the exit status;
// `last_line` gets the last non-empty line, `all_output` everything.
int run_command(const std::vector<std::string>& args, const std::filesystem::path& cwd = {}, const ToolkitLog& log = {},
                std::string* last_line = nullptr, std::string* all_output = nullptr);

// A release version: MAJOR.MINOR.PATCH with an optional -prerelease ("0.1.0-alpha.2"), ordered by
// SemVer precedence: 0.1.0-alpha.2 < 0.1.0-alpha.10 < 0.1.0-beta < 0.1.0 < 0.1.1.
struct ReleaseVersion {
  int major = 0;
  int minor = 0;
  int patch = 0;
  std::string prerelease;  // empty for a release

  std::strong_ordering operator<=>(const ReleaseVersion& o) const;
  bool operator==(const ReleaseVersion& o) const = default;
  std::string str() const;
};

// "0.1.0", "v0.1.0-alpha.2"; nullopt for anything else (a branch name, build metadata).
std::optional<ReleaseVersion> parse_version(std::string_view text);

// A range is the leading numbers of a version: "0" (0.x.y), "0.1" (0.1.x) or "0.1.2". A version is in it
// when those numbers match; its prereleases count too ("0.1.0-alpha.2" is in "0.1").
bool valid_version_range(std::string_view range);
bool version_in_range(std::string_view version, std::string_view range);

// Parse git tags output (e.g. from git ls-remote --tags --refs) into semantic versions, newest first.
// Releases only, unless `include_prereleases`.
std::vector<std::string> parse_release_tags(std::string_view ls_remote_output, bool include_prereleases = false);

// Why a clone of `url` at `ref` with HEAD `commit` must not install (#170), or empty: from the registry's own repo,
// a release tag must be pinned in the entry's `commits` and HEAD must be that commit. An entry with no pins (an
// older registry), another source, or a branch (dev) isn't checked.
std::string pin_error(const ToolkitEntry& entry, std::string_view url, std::string_view ref, std::string_view commit);

// Fetch release tags from remote repository; from the registry's repo, only the pinned ones.
std::vector<std::string> list_releases(const ToolkitEntry& entry, const ToolkitLog& log = {});

// An installed toolkit is outdated when a newer release exists, or, installed from main ("dev"), when main moved on.
bool toolkit_outdated(const ToolkitEntry& entry, const std::filesystem::path& repo_root = {});

// Locate the engine's root: a checkout or a release folder (commands.toml and engine/toolkit), else the
// installed share/paperboat.
std::filesystem::path find_repo_root(const std::filesystem::path& hint = {});

// The toolkit registry, the platform's toolkits.toml (simplicial#132): in $PAPERBOAT_DATA_DIR, else this
// prefix's share/paperboat, else beside the paperboat CLI ($PAPERBOAT_BIN, else on PATH: its prefix's
// share/paperboat or, a build, its own folder), else a paperboat checkout next to `repo_root`. Empty: none.
std::filesystem::path toolkit_registry(const std::filesystem::path& repo_root = {});
// What to say when there is none: where Simplicial looked and what to do.
extern const char* const kNoToolkitRegistry;

// Where toolkits are installed: <root>/engine/toolkit in a checkout (compiled into the engine), else
// $PAPERBOAT_HOME/toolkits, where each is built as a plugin against the installed SDK (pb#354).
std::filesystem::path toolkits_dir(const std::filesystem::path& root);
std::filesystem::path toolkit_dir(const std::filesystem::path& root, std::string_view name);

// A toolkit's web part as the page loads it (simplicial#400): the folder with its bundle (index.js, and index.css when
// it has styles). An installed toolkit's is its web-dist/ (`toolkit install` bundles it there); a toolkit a station
// module links from Paperboat's build image (paperboat#452) has one only where `paperboat module build` put it,
// $PAPERBOAT_HOME/web-parts/<name>@<version>/ (`version` then says which; the newest of each name). An installed
// toolkit's comes first. Sorted by name; a name is letters, digits, - and _.
struct WebPart {
  std::string name;
  std::filesystem::path dir;
  std::string version;
};
std::vector<WebPart> web_parts(const std::filesystem::path& root);
// The folder of `name`'s web part, as web_parts finds it, or empty.
std::filesystem::path web_part_dir(const std::filesystem::path& root, std::string_view name);
// The file the page server serves for `<name>/<file>`: only index.js or index.css of `name`'s web part, resolved, and
// only when it is really inside the toolkits folder or the paperboat home's web-parts/ (a link out of them is
// refused); else empty.
std::filesystem::path web_part_file(const std::filesystem::path& root, std::string_view name, std::string_view file);

// The cmake flags that ask for each of `toolkits` (the one installed and what it requires): -DPAPERBOAT_WITH_<NAME>=ON,
// the name in capitals, a dash an underscore. A dependency a toolkit uses when found keeps its first answer in the build
// folder's cache, so a retry after installing it built nothing (#362).
std::vector<std::string> plugin_configure_flags(const std::vector<std::string>& toolkits);

// What building a toolkit as a plugin needs that this computer lacks, in words ("CMake (cmake) and a C++ compiler
// (c++, g++ or clang++)"), or empty: `cmake` (platform::cmake_command's answer) runnable, and a C++ compiler ($CXX, else
// c++, g++ or clang++ on PATH). install_toolkit asks it before writing anything on an installed Simplicial (paperboat#444).
std::string plugin_build_tools_missing(const std::string& cmake);

// The command that installs what is missing (`cmake`, `compiler`) on `system` ("linux", "macos", "windows"; this
// computer's when empty), a Linux distribution told by `os_release` (/etc/os-release's text; read when empty): "sudo
// dnf install cmake gcc-c++". Empty when nothing is missing (QA of P8, B1).
std::string plugin_build_tools_command(bool cmake, bool compiler, std::string_view system = {},
                                       std::string_view os_release = {});

// The installed SDK next to this binary: <prefix>/lib*/cmake/Paperboat, or empty in a build tree (pb#177).
std::filesystem::path sdk_dir();

// Parse toolkits.toml text or file: its optional toolkits (base is the built-in one). Throws
// DescriptorError on invalid TOML or missing fields.
std::vector<ToolkitEntry> parse_toolkits_manifest(std::string_view toml_text);
std::vector<ToolkitEntry> load_toolkits_manifest(const std::filesystem::path& manifest_path);

// Toolkit names required by a station folder: its station.toml's `toolkits` (or `toolkit`), toolkit_requirements.toml
// (`toolkits`, `required`) and descriptor.toml's imports and templates, those of the `known` external toolkits (any,
// when `known` is empty). The one reader of a station's toolkits, as paperboat's `module toolkits` reads them.
std::vector<std::string> load_toolkit_requirements(const std::filesystem::path& station_dir,
                                                   const std::vector<ToolkitEntry>& known = {});

// All toolkits, paperboat's list or toolkits.toml (registry_entries), with `installed` and `required` populated;
// the built-in one alone, said once on stderr, when there is no registry.
std::vector<ToolkitEntry> list_toolkits(const std::filesystem::path& repo_root = {},
                                        const std::filesystem::path& station_dir = {}, bool fetch_versions = false);

// For a long-lived server (the station's, the page server): paperboat's toolkit list is asked for on a thread and the
// last answer (or toolkits.toml) used meanwhile, so a slow paperboat never holds a page or a start. Without it (a
// command), a listing waits for paperboat's answer, 10 s at most.
void paperboat_in_background(bool on = true);
// Ends the paperboat being asked for its toolkit list, if any: for a SIGINT/SIGTERM handler that stands in for the
// installer's own a while (ProcessRunner::run_stream's). Async-signal-safe; does nothing on Windows (a job ends it).
void end_paperboat_ask();
// Protocol JSON array for hello.toolkits / toolkits.status.
std::string toolkits_json(const std::vector<ToolkitEntry>& list, std::string_view busy_name = {},
                          std::string_view busy_state = {});

// Install or switch version of an optional toolkit in engine/toolkit/<name>.
// `source` is a git URL or a local folder; when empty, PAPERBOAT_TOOLKIT_REPO_<NAME> /
// PAPERBOAT_TOOLKIT_REPO, then the manifest's suggested `repo`, are tried. A local folder is
// copied; a URL is cloned. The manifest is never used at launch.
// `plugin`: the toolkit's WebAssembly plugin (<name>.plugin.wasm, simplicial#412), else $PAPERBOAT_ADDON_PLUGIN (how
// `paperboat package install` passes the one it fetched and checked). It must load, or nothing is installed; it is
// kept as <toolkit>/lib/<name>.plugin.wasm and nothing is built for that toolkit, so no compiler is needed. Without
// one, an installed Simplicial builds the native plugin. A checkout, or a build without Wasmtime, doesn't use it.
ToolkitResult install_toolkit(std::string_view name, std::string_view version = {},
                              const std::filesystem::path& repo_root = {}, const HostBuild& host = {},
                              const ToolkitLog& log = {}, std::string_view source = {},
                              const std::filesystem::path& plugin = {});

ToolkitResult uninstall_toolkit(std::string_view name, const std::filesystem::path& repo_root = {},
                                const HostBuild& host = {}, const ToolkitLog& log = {});

// Remote release versions/tags for an optional toolkit.
std::vector<std::string> list_toolkit_versions(std::string_view name, const std::filesystem::path& repo_root = {});

// Inspect blocks, station objects, and board instruments of a toolkit or package.
ToolkitInspectResult inspect_toolkit(std::string_view name, const Registry& registry = builtins(),
                                     const std::filesystem::path& repo_root = {});
std::string toolkit_inspect_json(const ToolkitInspectResult& res);
std::string toolkit_inspect_text(const ToolkitInspectResult& res);

}  // namespace paperboat::toolkit
