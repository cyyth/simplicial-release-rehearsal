#include "paperboat/toolkit/installer.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <map>
#include <regex>
#include <atomic>
#include <condition_variable>
#include <mutex>
#include <set>
#include <sstream>
#include <thread>
#include <tuple>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <sys/wait.h>
#include <sys/file.h>
#include <unistd.h>
#include <cerrno>
extern char** environ;
#endif

#include <nlohmann/json.hpp>
#include <toml++/toml.hpp>

#include "paperboat/toolkit/descriptor.hpp"
#include "paperboat/toolkit/self.hpp"
#include "paperboat/toolkit/platform.hpp"
#include "paperboat/toolkit/wasm_plugin.hpp"

namespace paperboat::toolkit {
namespace {

using nlohmann::json;
namespace fs = std::filesystem;

bool has_repo_markers(const fs::path& dir) {
  return !dir.empty() && fs::is_regular_file(dir / "commands.toml") && fs::is_directory(dir / "engine" / "toolkit");
}

fs::path walk_up(fs::path p) {
  std::error_code ec;
  p = fs::weakly_canonical(p, ec);
  while (!p.empty()) {
    if (has_repo_markers(p)) return p;
    const fs::path parent = p.parent_path();
    if (parent == p) break;
    p = parent;
  }
  return {};
}

#ifdef _WIN32
// cmd.exe: double quotes, a quote inside as \".
std::string shell_quote(std::string_view arg) {
  std::string out = "\"";
  for (char c : arg) {
    if (c == '"') out += "\\\"";
    else out += c;
  }
  out += "\"";
  return out;
}
FILE* open_pipe(const std::string& cmd) {
  return _popen(("\"" + cmd + "\"").c_str(), "r");
}  // cmd /c drops one outer pair of quotes
int close_pipe(FILE* f) { return _pclose(f); }
constexpr const char* kCommandPrefix = "";
constexpr const char* kCd = "cd /d ";
#else
std::string shell_quote(std::string_view arg) {
  std::string out = "'";
  for (char c : arg) {
    if (c == '\'') out += "'\\''";
    else out += c;
  }
  out += "'";
  return out;
}
FILE* open_pipe(const std::string& cmd) { return popen(cmd.c_str(), "r"); }
int close_pipe(FILE* f) { return pclose(f); }
constexpr const char* kCommandPrefix = "TMPDIR=/tmp XDG_RUNTIME_DIR=/tmp ";
constexpr const char* kCd = "cd ";
#endif

std::string trim_line(std::string s) {
  while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ' || s.back() == '\t')) s.pop_back();
  std::size_t i = 0;
  while (i < s.size() && (s[i] == ' ' || s[i] == '\t')) ++i;
  return s.substr(i);
}

int run_cmd(const std::vector<std::string>& args, const fs::path& cwd, const ToolkitLog& log,
            std::string* last_line = nullptr, std::string* all_output = nullptr) {
  std::string cmd = kCommandPrefix;
  if (!cwd.empty()) cmd += kCd + shell_quote(cwd.string()) + " && ";
  for (std::size_t i = 0; i < args.size(); ++i) {
    if (i > 0) cmd += ' ';
    cmd += shell_quote(args[i]);
  }
  cmd += " 2>&1";

  FILE* pipe = open_pipe(cmd);
  if (!pipe) {
    if (last_line) *last_line = "cannot start command";
    return -1;
  }
  std::array<char, 512> buf{};
  std::string line;
  while (fgets(buf.data(), static_cast<int>(buf.size()), pipe)) {
    if (all_output) *all_output += buf.data();
    line = trim_line(buf.data());
    // git warns on every shallow clone of an annotated tag (`warning: refs/tags/v0.1.0 <sha> is not
    // a commit!`); the clone is fine, and the line only alarms whoever reads the install log.
    if (line.starts_with("warning: refs/tags/") && line.ends_with("is not a commit!")) continue;
    if (!line.empty()) {
      if (last_line) *last_line = line;
      if (log) log("info", line);
    }
  }
  const int status = close_pipe(pipe);
  return status;
}

// An explicit `source` wins. Otherwise the per-toolkit env override, then the general override,
// then the manifest's suggested repo. The last is only a convenience for an explicit install;
// check/launch never call this.
std::string resolve_repo_url(const ToolkitEntry& entry, std::string_view source) {
  if (!source.empty()) return std::string(source);
  std::string upper = entry.name;
  std::ranges::transform(upper, upper.begin(), [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
  const std::string env_key = "PAPERBOAT_TOOLKIT_REPO_" + upper;
  if (const char* v = std::getenv(env_key.c_str()); v && *v) return v;
  if (const char* v = std::getenv("PAPERBOAT_TOOLKIT_REPO"); v && *v) return v;
  return entry.repo;
}

const ToolkitEntry* find_entry(const std::vector<ToolkitEntry>& list, std::string_view name) {
  auto it = std::ranges::find(list, name, &ToolkitEntry::name);
  return it == list.end() ? nullptr : &*it;
}

#ifdef _WIN32
// The .exe files under `build` (not its dependencies' or CMake's own) that a running process holds,
// renamed to <name>.exe.old; returns (program, where it went). A stale .old from an earlier
// install is removed first, unless that one still runs too.
std::vector<std::pair<fs::path, fs::path>> move_running_programs_aside(const fs::path& build) {
  std::vector<std::pair<fs::path, fs::path>> moved;
  std::error_code ec;
  for (auto it = fs::recursive_directory_iterator(build, ec); !ec && it != fs::recursive_directory_iterator();
       it.increment(ec)) {
    const fs::path& p = it->path();
    if (it->is_directory(ec)) {
      const std::string name = p.filename().string();
      if (name == "_deps" || name == "CMakeFiles") it.disable_recursion_pending();
      continue;
    }
    if (p.extension() != ".exe") continue;
    // a program that runs is open without FILE_SHARE_WRITE: opening it for writing fails
    if (std::FILE* f = nullptr; _wfopen_s(&f, p.c_str(), L"r+b") == 0 && f) {
      std::fclose(f);
      continue;
    }
    fs::path aside = p;
    aside += ".old";
    std::error_code rm;
    fs::remove(aside, rm);
    if (std::error_code mv; fs::rename(p, aside, mv), !mv) moved.emplace_back(p, aside);
  }
  return moved;
}
#endif

ToolkitResult rebuild_host(const HostBuild& host, const fs::path& root, const ToolkitLog& log) {
  if (host.skip_rebuild) return {true, "rebuild skipped"};
  fs::path src = host.source_dir;
  fs::path bld = host.build_dir;
  if (src.empty() && bld.empty()) {
    if (fs::is_regular_file(root / "engine" / "CMakeLists.txt")) {
      src = root / "engine";
      bld = src / "build";
    } else {
      return {true, "no host build configured"};
    }
  }
  if (!src.empty() && !fs::is_directory(src)) return {false, "source directory not found at " + src.string()};
  const auto build_guard = lock_build();  // one build at a time: a restart's rebuild may be waiting
  if (log) log("info", "reconfiguring build at " + bld.string() + "…");
  const std::string cmake = platform::cmake_command(bld);
  std::string last;
  // Only a build folder (a running station's): reconfigure it from its own cache.
  const std::vector<std::string> configure =
      src.empty() ? std::vector<std::string>{cmake, bld.string()}
                  : std::vector<std::string>{cmake, "-S", src.string(), "-B", bld.string()};
  if (run_cmd(configure, root, log, &last) != 0) {
    return {false, "cmake configure failed" + (last.empty() ? "" : ": " + last)};
  }
  if (log) log("info", "building…");
  std::vector<std::string> build = {cmake, "--build", bld.string()};
#ifdef _WIN32
  // Programs of this build that are running (this paperboat.exe, the scratchpad the console
  // started) cannot be overwritten on Windows, but they can be renamed: move them aside so the
  // link can write the new ones. Build the configuration this paperboat came from (Visual
  // Studio's default is Debug).
  std::error_code ec;
  const fs::path self = platform::exe_path();
  const auto moved = move_running_programs_aside(bld);
  std::string config = "Release";
  if (!self.empty()) {
    const std::string dir = self.parent_path().filename().string();
    if (dir == "Debug" || dir == "Release" || dir == "RelWithDebInfo" || dir == "MinSizeRel") config = dir;
  }
  build.insert(build.end(), {"--config", config});
#endif
  if (run_cmd(build, root, log, &last) != 0) {
#ifdef _WIN32
    // whatever was not linked again: put the program we moved aside back
    for (const auto& [program, aside] : moved)
      if (!fs::exists(program, ec)) fs::rename(aside, program, ec);
#endif
    return {false, "cmake build failed" + (last.empty() ? "" : ": " + last)};
  }
  return {true, "build succeeded"};
}

// The first link under `root` that points outside it ("" when none): a toolkit's files are copied and built, so a link
// out would carry, or let the build read, what it points at (an ssh key; paperboat#269 review). Links inside are fine.
std::string link_out(const fs::path& root) {
  std::error_code ec;
  const fs::path base = fs::canonical(root, ec);
  if (ec) return {};
  for (fs::recursive_directory_iterator it(base, ec), end; !ec && it != end; it.increment(ec)) {  // never into a link
    if (!it->is_symlink()) continue;
    std::error_code lec;
    const fs::path link = fs::read_symlink(it->path(), lec);
    const fs::path to = fs::weakly_canonical(it->path().parent_path() / link, lec);
    const fs::path rel = to.lexically_relative(base);
    if (lec || rel.empty() || *rel.begin() == "..")
      return it->path().lexically_relative(base).generic_string() + " -> " + link.generic_string();
  }
  return {};
}

// Extract the toolkit folder from a cloned repository into `target_dir`.
ToolkitResult materialize_toolkit(const fs::path& clone_dir, std::string_view name, const fs::path& target_dir) {
  fs::path src_dir;
  if (fs::is_regular_file(clone_dir / "toolkit.toml")) {
    src_dir = clone_dir;
  } else if (fs::is_regular_file(clone_dir / "engine" / "toolkit" / name / "toolkit.toml")) {
    src_dir = clone_dir / "engine" / "toolkit" / name;
  } else {
    return {false, "repository does not contain toolkit.toml"};
  }

  std::error_code ec;
  fs::remove_all(target_dir, ec);
  fs::create_directories(target_dir.parent_path(), ec);
  if (src_dir == clone_dir) {
    fs::rename(clone_dir, target_dir, ec);
    if (ec) {
      ec.clear();
      fs::copy(clone_dir, target_dir, fs::copy_options::recursive | fs::copy_options::copy_symlinks, ec);
      fs::remove_all(clone_dir);
    }
  } else {
    fs::copy(src_dir, target_dir, fs::copy_options::recursive | fs::copy_options::copy_symlinks, ec);
    // A toolkit repository may keep its examples at the root; install them next to the
    // toolkit so the CLI finds them under engine/toolkit/<name>/examples.
    std::error_code examples_ec;
    if (!ec && fs::is_directory(clone_dir / "examples", examples_ec)) {
      fs::copy(clone_dir / "examples", target_dir / "examples",
               fs::copy_options::recursive | fs::copy_options::copy_symlinks, ec);
    }
    fs::remove_all(clone_dir);
  }
  if (ec || !fs::is_regular_file(target_dir / "toolkit.toml")) {
    return {false, "failed to install toolkit files into " + target_dir.string()};
  }
  // a link that was inside the repository can point outside the toolkit's own folder once that folder is copied alone
  if (const std::string out = link_out(target_dir); !out.empty()) {
    fs::remove_all(target_dir, ec);
    return {false,
            "the toolkit links outside itself (" + out + "), so it was not installed: it links outside its folder"};
  }
  return {true, {}};
}

// An install in progress, or one whose build failed or was cancelled, leaves this file: its files are
// on disk but it is not usable, so it lists as not installed until an install finishes.
constexpr const char* kInstalling = ".installing";

bool ready(const fs::path& toolkit_dir) {
  return fs::is_regular_file(toolkit_dir / "toolkit.toml") && !fs::exists(toolkit_dir / kInstalling);
}

// An installed toolkit's host plugin: "wasm" when lib/<name>.plugin.wasm is there (the engine loads it first), else
// "native" for its library (libpaperboat_plugin_<name>.so, .dylib or .dll), else none (a checkout compiles it in).
std::string plugin_kind(const fs::path& toolkit_dir, std::string_view name) {
  std::error_code ec;
  const fs::path lib = toolkit_dir / "lib";
  if (fs::is_regular_file(lib / (std::string(name) + ".plugin.wasm"), ec)) return "wasm";
  for (const char* ext : {".so", ".dylib", ".dll"})
    if (fs::is_regular_file(lib / ("libpaperboat_plugin_" + std::string(name) + ext), ec) ||
        fs::is_regular_file(lib / ("paperboat_plugin_" + std::string(name) + ext), ec))
      return "native";
  return "";
}

// Marker file helpers
std::string read_marker_version(const fs::path& toolkit_dir) {
  const fs::path marker = toolkit_dir / ".paperboat-toolkit.json";
  if (!fs::is_regular_file(marker)) return "";
  try {
    std::ifstream in(marker);
    const json j = json::parse(in);
    return j.value("version", "");
  } catch (...) {
    return "";
  }
}

void write_marker(const fs::path& toolkit_dir, std::string_view version, std::string_view ref,
                  std::string_view commit) {
  const fs::path marker = toolkit_dir / ".paperboat-toolkit.json";
  try {
    json j = {{"version", std::string(version)}, {"ref", std::string(ref)}, {"commit", std::string(commit)}};
    std::ofstream out(marker);
    out << j.dump(2) << "\n";
  } catch (...) {
  }
}

// SemVer §11: dot-separated identifiers, numeric ones compared as numbers and before alphanumeric ones.
std::strong_ordering compare_prerelease(std::string_view a, std::string_view b) {
  const auto numeric = [](std::string_view s) {
    return !s.empty() && std::ranges::all_of(s, [](char c) { return c >= '0' && c <= '9'; });
  };
  while (!a.empty() && !b.empty()) {
    const auto da = a.find('.'), db = b.find('.');
    const std::string_view x = a.substr(0, da), y = b.substr(0, db);
    a = da == std::string_view::npos ? std::string_view{} : a.substr(da + 1);
    b = db == std::string_view::npos ? std::string_view{} : b.substr(db + 1);
    const bool nx = numeric(x), ny = numeric(y);
    std::strong_ordering c = std::strong_ordering::equal;
    if (nx && ny) c = x.size() != y.size() ? x.size() <=> y.size() : x.compare(y) <=> 0;
    else if (nx != ny) c = nx ? std::strong_ordering::less : std::strong_ordering::greater;
    else c = x.compare(y) <=> 0;
    if (c != 0) return c;
  }
  return a.empty() == b.empty() ? std::strong_ordering::equal
         : a.empty()            ? std::strong_ordering::less
                                : std::strong_ordering::greater;
}

// 1 to `max` dot-separated numbers ("0", "0.1", "0.1.2"); empty when it is not that.
std::vector<int> leading_numbers(std::string_view s, std::size_t max) {
  std::vector<int> out;
  while (true) {
    const auto dot = s.find('.');
    const std::string_view part = s.substr(0, dot);
    int n = 0;
    const auto [end, ec] = std::from_chars(part.data(), part.data() + part.size(), n);
    if (part.empty() || ec != std::errc{} || end != part.data() + part.size() || out.size() == max) return {};
    out.push_back(n);
    if (dot == std::string_view::npos) return out;
    s.remove_prefix(dot + 1);
  }
}

}  // namespace

int run_command(const std::vector<std::string>& args, const fs::path& cwd, const ToolkitLog& log,
                std::string* last_line, std::string* all_output) {
  return run_cmd(args, cwd, log, last_line, all_output);
}

std::strong_ordering ReleaseVersion::operator<=>(const ReleaseVersion& o) const {
  if (auto c = std::tie(major, minor, patch) <=> std::tie(o.major, o.minor, o.patch); c != 0) return c;
  if (prerelease.empty() || o.prerelease.empty())  // a release is newer than its prereleases
    return prerelease.empty() == o.prerelease.empty() ? std::strong_ordering::equal
           : prerelease.empty()                       ? std::strong_ordering::greater
                                                      : std::strong_ordering::less;
  return compare_prerelease(prerelease, o.prerelease);
}

std::string ReleaseVersion::str() const {
  std::string s = std::to_string(major) + "." + std::to_string(minor) + "." + std::to_string(patch);
  return prerelease.empty() ? s : s + "-" + prerelease;
}

std::optional<ReleaseVersion> parse_version(std::string_view text) {
  if (text.starts_with('v')) text.remove_prefix(1);
  const auto dash = text.find('-');
  const auto core = leading_numbers(text.substr(0, dash), 3);
  if (core.size() != 3) return std::nullopt;
  ReleaseVersion v{core[0], core[1], core[2], {}};
  if (dash != std::string_view::npos) {
    const std::string_view pre = text.substr(dash + 1);
    static const std::regex ident(R"([0-9A-Za-z-]+(\.[0-9A-Za-z-]+)*)");
    if (!std::regex_match(pre.begin(), pre.end(), ident)) return std::nullopt;
    v.prerelease = std::string(pre);
  }
  return v;
}

// One install or uninstall at a time in this process (#178): two windows asking at once would clone into the same
// stage folder and build in one tree.
static std::unique_lock<std::mutex> lock_install() {
  static std::mutex installs;
  return std::unique_lock<std::mutex>(installs);
}

// And across processes (#212): two stations, or a station and the page server, install into the same toolkits folder.
// An flock on <toolkits>/.install.lock, held while this lives; the lock goes with the process if it dies.
constexpr auto kInstallWait = std::chrono::minutes(30);  // a slow machine's clone and build of a big toolkit
const char* const kInstallBusy =
    "another toolkit install has run for 30 minutes and still holds the toolkits folder: try again when it ends";

class InstallFileLock {
 public:
  // Waits for another process's install, saying so, at most kInstallWait; held() says whether it got the lock.
  InstallFileLock(const fs::path& toolkits, const ToolkitLog& log) {
#ifndef _WIN32
    std::error_code ec;
    fs::create_directories(toolkits, ec);
    fd_ = ::open((toolkits / ".install.lock").c_str(), O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (fd_ < 0) return;  // no lock file to take (a read-only folder): the install itself will say what is wrong
    for (const auto until = std::chrono::steady_clock::now() + kInstallWait;;) {
      if (::flock(fd_, LOCK_EX | LOCK_NB) == 0) return;
      if (errno != EWOULDBLOCK && errno != EINTR) return;
      if (!said_ && log) log("info", "waiting for another toolkit install to finish…");
      said_ = true;
      if (std::chrono::steady_clock::now() > until) {
        ::close(fd_);
        fd_ = -1;
        timed_out_ = true;
        return;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(200));
    }
#else
    (void)toolkits,
        (void)log;  // shortcut: the process lock only on Windows; LockFileEx when two Windows processes install at once
#endif
  }
  [[nodiscard]] bool timed_out() const { return timed_out_; }
  InstallFileLock(const InstallFileLock&) = delete;
  InstallFileLock& operator=(const InstallFileLock&) = delete;
  ~InstallFileLock() {
#ifndef _WIN32
    if (fd_ >= 0) ::close(fd_);
#endif
  }

 private:
  int fd_ = -1;
  bool said_ = false, timed_out_ = false;
};

// One cmake build at a time in this process: two that touch the same build folder at once fail on
// each other's files (MSBuild's .lib and .pdb), which is how a project broke during an install and
// a restart build that overlapped. Take this before configuring or building.
std::unique_lock<std::mutex> lock_build() {
  static std::mutex builds;
  return std::unique_lock<std::mutex>(builds);
}

bool valid_version_range(std::string_view range) { return !leading_numbers(range, 3).empty(); }

bool version_in_range(std::string_view version, std::string_view range) {
  const auto v = parse_version(version);
  const auto r = leading_numbers(range, 3);
  if (!v || r.empty()) return false;
  const int parts[] = {v->major, v->minor, v->patch};
  return std::equal(r.begin(), r.end(), parts);
}

std::vector<std::string> parse_release_tags(std::string_view ls_remote_output, bool include_prereleases) {
  std::istringstream stream{std::string(ls_remote_output)};
  std::vector<ReleaseVersion> parsed;
  for (std::string line; std::getline(stream, line);) {
    while (!line.empty() && std::isspace(static_cast<unsigned char>(line.back()))) line.pop_back();
    const auto at = line.find("refs/tags/");
    if (at == std::string::npos) continue;
    std::string_view tag = std::string_view(line).substr(at + 10);
    if (tag.ends_with("^{}")) tag.remove_suffix(3);
    const auto v = parse_version(tag);
    if (!v || (!include_prereleases && !v->prerelease.empty())) continue;
    if (std::ranges::find(parsed, *v) == parsed.end()) parsed.push_back(*v);
  }
  std::ranges::sort(parsed, std::greater<>{});  // newest first
  std::vector<std::string> out;
  out.reserve(parsed.size());
  for (const auto& p : parsed) out.push_back(p.str());
  return out;
}

std::vector<std::string> list_releases(const ToolkitEntry& entry, const ToolkitLog& log) {
  const std::string url = resolve_repo_url(entry, {});
  std::string out;
  std::string last;
  // The raw ls-remote listing is parsed, not shown: it would fill the install log with hashes.
  if (run_cmd({"git", "ls-remote", "--tags", "--refs", url}, {}, {}, &last, &out) != 0) {
    if (log) log("warn", "could not list tags from " + url);
    return {};
  }
  auto versions = parse_release_tags(out);
  if (url == entry.repo && !entry.commits.empty())  // a tag not pinned yet would only be refused at install
    std::erase_if(versions,
                  [&](const std::string& v) { return !entry.commits.contains("v" + v) && !entry.commits.contains(v); });
  return versions;
}

std::string pin_error(const ToolkitEntry& entry, std::string_view url, std::string_view ref, std::string_view commit) {
  if (url != entry.repo || entry.commits.empty() || ref == "main" || ref == "dev" || ref == "local") return {};
  const auto pin = entry.commits.find(std::string(ref));
  if (pin == entry.commits.end())
    return "toolkit \"" + entry.name + "\" " + std::string(ref) +
           " isn't pinned in toolkits.toml: update paperboat for newer " + "releases, or install it from --repo";
  if (pin->second != commit)
    return "toolkit \"" + entry.name + "\" " + std::string(ref) + " is commit " + std::string(commit) +
           ", but toolkits.toml pins " + pin->second + ": the tag moved, so it was not installed";
  return {};
}

// An installed package: <prefix>/bin/simplicial-engine with its files in <prefix>/share/paperboat.
fs::path install_root() {
  const fs::path exe = platform::exe_path();
  if (exe.empty()) return {};
  const fs::path share = exe.parent_path().parent_path() / "share" / "paperboat";
  return fs::is_directory(share / "protocol") ? share : fs::path{};
}

const char* const kNoToolkitRegistry =
    "no toolkit registry: Simplicial lists the optional toolkits from paperboat's toolkits.toml, not found here "
    "(install paperboat, or set PAPERBOAT_DATA_DIR to the folder that holds it); only the built-in toolkits are listed";

// The paperboat CLIs, in the order they are tried: $PAPERBOAT_BIN, then each `paperboat` on PATH as a shell finds the
// command (absolute entries only, never `.`, a project folder; an executable file).
static std::vector<fs::path> paperboat_clis() {
  std::vector<fs::path> out;
  if (const char* b = std::getenv("PAPERBOAT_BIN"); b && *b) out.emplace_back(b);
  if (const char* path = std::getenv("PATH")) {
#ifdef _WIN32
    constexpr char sep = ';';
    const char* const name = "paperboat.exe";
#else
    constexpr char sep = ':';
    const char* const name = "paperboat";
#endif
    std::error_code ec;
    std::istringstream dirs(path);
    for (std::string dir; std::getline(dirs, dir, sep);)
      if (const fs::path f = fs::path(dir) / name;
          fs::path(dir).is_absolute() && fs::is_regular_file(f, ec) &&
          (fs::status(f, ec).permissions() & fs::perms::owner_exec) != fs::perms::none)
        out.push_back(f);
  }
  return out;
}

fs::path toolkit_registry(const fs::path& repo_root) {
  std::error_code ec;
  const auto in = [&](const fs::path& dir) { return !dir.empty() && fs::is_regular_file(dir / "toolkits.toml", ec); };
  if (const char* d = std::getenv("PAPERBOAT_DATA_DIR"); d && *d)
    return in(d) ? fs::path(d) / "toolkits.toml" : fs::path{};
  // a paperboat CLI's registry: <prefix>/share/paperboat when installed, its own folder when built
  const auto beside = [&](const fs::path& exe) -> fs::path {
    const fs::path bin = fs::weakly_canonical(exe, ec).parent_path();
    for (const fs::path& dir : {bin.parent_path() / "share" / "paperboat", bin})
      if (in(dir)) return dir / "toolkits.toml";
    return {};
  };
  if (const fs::path exe = platform::exe_path(); !exe.empty())
    if (const fs::path dir = exe.parent_path().parent_path() / "share" / "paperboat"; in(dir))
      return dir / "toolkits.toml";
  for (const fs::path& cli : paperboat_clis())
    if (auto p = beside(cli); !p.empty()) return p;
  const fs::path root = repo_root.empty() ? find_repo_root() : repo_root;
  if (!root.empty() && in(root.parent_path() / "paperboat")) return root.parent_path() / "paperboat" / "toolkits.toml";
  return {};
}

// A toolkit's name is a package name, as paperboat's CLI checks it: it becomes a folder (toolkit_dir), so never `..`.
static bool valid_toolkit_name(std::string_view n) {
  static const std::regex re(R"([a-z0-9][a-z0-9-]{0,63})");
  return std::regex_match(n.begin(), n.end(), re);
}

#ifndef _WIN32
// The paperboat being asked (its process group), killed if this process exits first, or is ended by SIGINT or SIGTERM:
// nothing outlives it.
static std::atomic<pid_t> g_asking{0};
static struct sigaction g_old_int{}, g_old_term{};
static std::atomic<bool> g_spawning{false};  // from just before posix_spawn until g_asking names it
static std::atomic<int> g_deferred{0};  // a signal that came meanwhile, on any thread: taken by exchange, once
static siginfo_t g_deferred_info{};  // and its siginfo, passed on with it

// What was there before ours: the default (re-raised, so this process ends by it as it would have), or the handler that
// was installed, given the same siginfo. Never SIG_IGN: ours isn't installed over an ignored signal.
static void chain(int sig, siginfo_t* info, void* context) {
  const struct sigaction& old = sig == SIGINT ? g_old_int : g_old_term;
  if (old.sa_handler == SIG_DFL) {
    sigaction(sig, &old, nullptr);
    raise(sig);
  } else if (old.sa_flags & SA_SIGINFO) {
    old.sa_sigaction(sig, info, context);
  } else {
    old.sa_handler(sig);
  }
}

// SIGINT, SIGTERM: kills the paperboat being asked, then chain(). While one is being started (its pid not known yet),
// the signal is left in g_deferred for the spawning thread, unless that thread has already looked: whichever side takes
// it by exchange finishes it, so it is never lost nor done twice. g_spawning is read before g_asking, and again after
// finding none, so a start that begins meanwhile still gets it. Async-signal-safe: atomics, kill, sigaction, raise.
static void end_asking(int sig, siginfo_t* info, void* context) {
  for (;;) {
    if (g_spawning.load()) {
      if (info) g_deferred_info = *info;
      g_deferred.store(sig);
      if (g_spawning.load() || g_deferred.exchange(0) == 0) return;  // the spawning thread takes it, or already took it
    }
    if (const pid_t p = g_asking.load()) {
      kill(-p, SIGKILL);
      break;
    }
    if (!g_spawning.load()) break;  // nothing asked, nor being started
  }
  chain(sig, info, context);
}

// For another SIGINT/SIGTERM handler that stands in for ours a while (ProcessRunner::run_stream): ends the paperboat
// being asked. Async-signal-safe.
void end_paperboat_ask() {
  if (const pid_t p = g_asking.load()) kill(-p, SIGKILL);
}

// `cli toolkit list --json`'s output, read straight from a pipe (no FILE*: a stdio lock held by a blocked read would
// hold exit()'s flush), or none: it failed, took longer than `limit`, or printed more than `cap`. Then its whole
// process group is killed. Its stderr is dropped.
static std::optional<std::string> run_capped(const fs::path& cli, std::chrono::seconds limit, std::size_t cap) {
  static std::once_flag hooks;
  std::call_once(hooks, [] {
    std::atexit([] {
      if (const pid_t p = g_asking.load()) kill(-p, SIGKILL);
    });
    for (const auto& [sig, old] : {std::pair{SIGINT, &g_old_int}, std::pair{SIGTERM, &g_old_term}}) {
      if (sigaction(sig, nullptr, old) != 0 || old->sa_handler == SIG_IGN) continue;  // ignored stays ignored
      struct sigaction sa{};
      sa.sa_sigaction = end_asking;
      sa.sa_flags = SA_SIGINFO | (old->sa_flags & SA_RESTART);  // restarts calls as the old one did
      sigemptyset(&sa.sa_mask);
      sigaction(sig, &sa, nullptr);
    }
  });
  int fds[2];
#ifdef __linux__
  if (pipe2(fds, O_CLOEXEC) != 0) return std::nullopt;  // never inherited by a process another thread starts
#else
  if (pipe(fds) != 0) return std::nullopt;
  fcntl(fds[0], F_SETFD, FD_CLOEXEC);
  fcntl(fds[1], F_SETFD, FD_CLOEXEC);
#endif
  posix_spawn_file_actions_t files;
  posix_spawn_file_actions_init(&files);
  posix_spawn_file_actions_adddup2(&files, fds[1], 1);
  posix_spawn_file_actions_addclose(&files, fds[0]);
  posix_spawn_file_actions_addclose(&files, fds[1]);
  posix_spawn_file_actions_addopen(&files, 2, "/dev/null", O_WRONLY, 0);
  posix_spawnattr_t attr;
  posix_spawnattr_init(&attr);
  sigset_t none;
  sigemptyset(&none);
  posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETPGROUP | POSIX_SPAWN_SETSIGMASK);
  posix_spawnattr_setpgroup(&attr, 0);
  posix_spawnattr_setsigmask(&attr, &none);  // never the spawning thread's mask (a server thread may block signals)
  const std::string path = cli.string();
  char* argv[] = {const_cast<char*>(path.c_str()), const_cast<char*>("toolkit"), const_cast<char*>("list"),
                  const_cast<char*>("--json"), nullptr};
  pid_t pid = 0;
  g_spawning = true;  // a SIGINT or SIGTERM on any thread until g_asking names it is finished below (end_asking)
  const int spawned = posix_spawnp(&pid, path.c_str(), &files, &attr, argv, environ);
  if (spawned == 0) g_asking = pid;
  g_spawning = false;
  if (const int sig = g_deferred.exchange(0)) {
    if (spawned == 0) kill(-pid, SIGKILL);
    siginfo_t info = g_deferred_info;
    chain(sig, &info, nullptr);
  }
  posix_spawn_file_actions_destroy(&files);
  posix_spawnattr_destroy(&attr);
  close(fds[1]);
  if (spawned != 0) {
    close(fds[0]);
    return std::nullopt;
  }
  const auto deadline = std::chrono::steady_clock::now() + limit;
  const auto left = [&] {
    return static_cast<int>(std::max<std::int64_t>(
        0, std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now()).count()));
  };
  std::string out;
  bool ok = true;
  for (std::array<char, 65536> buf{};;) {
    pollfd p{fds[0], POLLIN, 0};
    const int r = left() > 0 ? poll(&p, 1, left()) : 0;
    if (r < 0 && errno == EINTR) continue;
    if (r <= 0) {
      ok = false;  // timed out
      break;
    }
    const ssize_t n = read(fds[0], buf.data(), buf.size());
    if (n < 0 && errno == EINTR) continue;
    if (n <= 0) break;  // its output ended
    out.append(buf.data(), static_cast<std::size_t>(n));
    if (out.size() > cap) {
      ok = false;
      break;
    }
  }
  close(fds[0]);
  int status = 0;
  // its output ended; it exits now, or by the deadline, else it is killed too
  while (ok && waitpid(pid, &status, WNOHANG) == 0) {
    if (left() == 0) ok = false;
    else std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  if (!ok) {
    kill(-pid, SIGKILL);
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {
    }
  }
  g_asking = 0;
  if (!ok || !WIFEXITED(status) || WEXITSTATUS(status) != 0) return std::nullopt;
  return out;
}
#else
void end_paperboat_ask() {}  // its job ends it with this process

// `cli toolkit list --json`'s output (Windows), or none: it failed, took longer than `limit`, or printed more than
// `cap`. paperboat runs in a job that ends it, and whatever it starts, when this process ends however it ends
// (KILL_ON_JOB_CLOSE), or on time or size here. It inherits its stdout pipe and NUL, nothing else (HANDLE_LIST, as
// process_win.cpp does); its stderr is dropped.
static std::optional<std::string> run_capped(const fs::path& cli, std::chrono::seconds limit, std::size_t cap) {
  // its full path, run as that file (lpApplicationName): a relative PAPERBOAT_BIN never goes through the search order
  std::error_code ec;
  const fs::path exe = fs::absolute(cli, ec);
  if (ec || !fs::is_regular_file(exe, ec)) return std::nullopt;
  // both ends, and NUL, non-inheritable: only for the CreateProcessW call is its end inheritable, so a process another
  // thread starts meanwhile (a _popen) never holds the pipe open
  HANDLE out_r = nullptr, out_w = nullptr;
  if (!CreatePipe(&out_r, &out_w, nullptr, 0)) return std::nullopt;
  HANDLE nul = CreateFileW(L"NUL", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
  HANDLE job = CreateJobObjectW(nullptr, nullptr);
  JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
  limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
  if (job) SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits, sizeof(limits));
  const auto close = [](HANDLE& h) {
    if (h && h != INVALID_HANDLE_VALUE) CloseHandle(h);
    h = nullptr;
  };
  HANDLE inherit[] = {out_w, nul};
  SIZE_T size = 0;
  InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
  std::vector<char> storage(size);
  auto* attrs = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.data());
  PROCESS_INFORMATION pi{};
  bool started = job && nul != INVALID_HANDLE_VALUE && InitializeProcThreadAttributeList(attrs, 1, 0, &size);
  if (started) {
    started = UpdateProcThreadAttribute(attrs, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherit, sizeof(inherit), nullptr,
                                        nullptr);
    STARTUPINFOEXW si{};
    si.StartupInfo.cb = sizeof(si);
    si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    si.StartupInfo.hStdInput = nul;
    si.StartupInfo.hStdOutput = out_w;
    si.StartupInfo.hStdError = nul;
    si.lpAttributeList = attrs;
    std::wstring line = L"\"" + exe.wstring() + L"\" toolkit list --json";  // a Windows path never holds a quote
    const std::wstring app = exe.wstring();
    SetHandleInformation(out_w, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT);
    SetHandleInformation(nul, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT);
    started = started && CreateProcessW(app.c_str(), line.data(), nullptr, nullptr, TRUE,
                                        CREATE_SUSPENDED | CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT, nullptr,
                                        nullptr, &si.StartupInfo, &pi);
    SetHandleInformation(out_w, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(nul, HANDLE_FLAG_INHERIT, 0);
    DeleteProcThreadAttributeList(attrs);
  }
  close(out_w);
  close(nul);
  if (!started) {
    close(out_r);
    close(job);
    return std::nullopt;
  }
  // before it runs a line, so whatever it starts is in the job too; outside one, no timeout could stop it: never run
  if (!AssignProcessToJobObject(job, pi.hProcess)) {
    TerminateProcess(pi.hProcess, 1);
    WaitForSingleObject(pi.hProcess, 5000);
    close(pi.hThread);
    close(pi.hProcess);
    close(out_r);
    close(job);
    return std::nullopt;
  }
  ResumeThread(pi.hThread);
  close(pi.hThread);
  const auto deadline = std::chrono::steady_clock::now() + limit;
  std::string out;
  bool ok = true;
  for (std::array<char, 65536> buf{};;) {
    if (std::chrono::steady_clock::now() >= deadline) {
      ok = false;  // timed out
      break;
    }
    DWORD avail = 0;
    if (!PeekNamedPipe(out_r, nullptr, 0, nullptr, &avail, nullptr)) break;  // its output ended and is drained
    if (avail == 0) {
      Sleep(10);
      continue;
    }
    DWORD n = 0;
    if (!ReadFile(out_r, buf.data(), static_cast<DWORD>(std::min<std::size_t>(avail, buf.size())), &n, nullptr) ||
        n == 0)
      break;
    out.append(buf.data(), n);
    if (out.size() > cap) {
      ok = false;
      break;
    }
  }
  close(out_r);
  DWORD code = 1;
  if (ok) {
    const auto left =
        std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now()).count();
    ok = WaitForSingleObject(pi.hProcess, static_cast<DWORD>(std::max<long long>(0, left))) == WAIT_OBJECT_0 &&
         GetExitCodeProcess(pi.hProcess, &code);
  }
  if (!ok) TerminateJobObject(job, 1);
  close(pi.hProcess);
  close(job);  // KILL_ON_JOB_CLOSE: anything it left running ends here
  if (!ok || code != 0) return std::nullopt;
  return out;
}
#endif

static constexpr auto kPaperboatWait = std::chrono::seconds(10);

// `paperboat toolkit list --json` as toolkit entries, or none: what it prints is read up to 8 MB and for 10 s at most
// (else it is killed), and parsed keeping only the fields used. None when it fails or is older (no `commits`). An entry
// whose name isn't a package name is skipped.
static std::optional<std::vector<ToolkitEntry>> ask_paperboat(const fs::path& cli) {
  auto out = run_capped(cli, kPaperboatWait, 8u << 20);
  if (!out) return std::nullopt;
  static const std::set<std::string> kept = {"name", "kind", "repo", "description", "needs", "blocks", "commits"};
  const json::parser_callback_t only_used = [](int depth, json::parse_event_t event, json& parsed) {
    return !(depth == 2 && event == json::parse_event_t::key && !kept.contains(parsed.get<std::string>()));
  };
  const json doc = json::parse(*out, only_used, /*allow_exceptions=*/false);
  out.reset();
  if (!doc.is_array() || doc.empty() ||
      !std::ranges::all_of(doc, [](const json& t) { return t.is_object() && t.contains("commits"); }))
    return std::nullopt;
  const auto text = [](const json& t, const char* f) {
    return t.contains(f) && t[f].is_string() ? t[f].get<std::string>() : std::string();
  };
  const auto list = [](const json& t, const char* f) {
    std::vector<std::string> v;
    if (t.contains(f) && t[f].is_array())
      for (const auto& x : t[f])
        if (x.is_string()) v.push_back(x.get<std::string>());
    return v;
  };
  std::vector<ToolkitEntry> got;
  for (const auto& t : doc) {
    if (text(t, "kind") == "base") continue;  // built in: list_toolkits' first entry
    ToolkitEntry e;
    e.name = text(t, "name");
    if (!valid_toolkit_name(e.name)) {
      std::cerr << "simplicial: paperboat listed a toolkit named '" << e.name << "': not a package name, skipped\n";
      continue;
    }
    e.repo = text(t, "repo");
    e.description = text(t, "description");
    e.blocks = list(t, "blocks");
    e.needs = list(t, "needs");
    if (t["commits"].is_object())
      for (const auto& [tag, sha] : t["commits"].items())
        if (sha.is_string()) e.commits.emplace(tag, sha.get<std::string>());
    got.push_back(std::move(e));
  }
  return got;
}

static std::atomic<bool> g_in_background{false};
void paperboat_in_background(bool on) { g_in_background = on; }

// The toolkits as paperboat lists them (pb#256): `paperboat toolkit list --json`, the toolkit packages of its indexes
// with their needs, blocks and pinned commits. Simplicial never reads an index itself: paperboat's cache, signature
// check and resolver are the one place. The answer is kept 5 s. A command waits for it (10 s at most); a long-lived
// server (paperboat_in_background) asks on a thread and takes what there is meanwhile, so a slow paperboat never holds
// a page or a start, except an install (`wait`). None, so toolkits.toml (kept for one release), when there is no
// answer (yet), it failed or timed out, or there is no paperboat.
static std::optional<std::vector<ToolkitEntry>> paperboat_entries(bool wait) {
  constexpr auto kFresh = std::chrono::seconds(5);
  struct State {
    std::mutex mutex;
    std::condition_variable done;
    std::string key;  // the CLI and home the answer is for
    std::chrono::steady_clock::time_point at;
    std::optional<std::vector<ToolkitEntry>> last;
    bool asking = false;
  };
  static State* st = new State;  // never destroyed: a background ask may still finish while exit runs
  const auto clis = paperboat_clis();
  if (clis.empty()) return std::nullopt;
  const char* home = std::getenv("PAPERBOAT_HOME");
  const std::string key = clis.front().string() + "\n" + (home ? home : "");
  std::unique_lock lock(st->mutex);
  if (key == st->key && std::chrono::steady_clock::now() - st->at < kFresh) return st->last;
  if (key != st->key) st->last.reset();  // another paperboat or home: never its answer
  if (!st->asking) {
    st->asking = true;
    const auto ask = [cli = clis.front(), key] {
      auto got = ask_paperboat(cli);  // ends by kPaperboatWait, its process killed if it hasn't
      if (!got)
        std::cerr
            << "simplicial: no toolkit list from paperboat (it failed, or didn't answer in 10 s): toolkits.toml is used\n";
      std::lock_guard l(st->mutex);
      st->asking = false;
      st->key = key;
      st->at = std::chrono::steady_clock::now();
      st->last = std::move(got);
      st->done.notify_all();
    };
    if (wait || !g_in_background) {
      lock.unlock();
      ask();
      lock.lock();
    } else {
      std::thread(ask).detach();
    }
  }
  if (wait || !g_in_background)
    st->done.wait(lock, [&] { return !st->asking; });  // another caller's ask: it ends by 10 s too
  return key == st->key ? st->last : std::nullopt;
}

// The registry's toolkits: paperboat's list, else toolkits.toml ($PAPERBOAT_DATA_DIR's always: a fixture, or a
// checkout's), or none with `why` set when there is neither.
// `wait`: an install or uninstall, which may wait (up to 10 s) for paperboat's answer; never the UI or a station's start.
static std::vector<ToolkitEntry> registry_entries(const fs::path& root, std::string* why = nullptr, bool wait = false) {
  const char* data = std::getenv("PAPERBOAT_DATA_DIR");
  if (!(data && *data))
    if (auto from_cli = paperboat_entries(wait)) return *from_cli;
  const fs::path registry = toolkit_registry(root);
  if (registry.empty()) {
    if (why) *why = kNoToolkitRegistry;
    return {};
  }
  return load_toolkits_manifest(registry);
}

fs::path find_repo_root(const fs::path& hint) {
  if (const char* env = std::getenv("PAPERBOAT_ROOT"); env && *env) {
    if (auto p = walk_up(env); !p.empty()) return p;
  }
  if (!hint.empty()) {
    if (auto p = walk_up(hint); !p.empty()) return p;
  }
  if (auto p = walk_up(fs::current_path()); !p.empty()) return p;
  // A binary built in a checkout (engine/build/...) finds it from where it runs.
  if (const fs::path exe = platform::exe_path(); !exe.empty()) {
    if (auto p = walk_up(exe.parent_path()); !p.empty()) return p;
  }
  return install_root();
}

fs::path toolkits_dir(const fs::path& root) {
  // A checkout (the engine's sources) builds its toolkits into the engine; an installed paperboat, or an
  // app's release folder (no engine sources, simplicial#124), keeps them per user and builds each one as a
  // plugin against its SDK (pb#354), where the SDK's find_package and the scratchpad's loader look.
  std::error_code ec;
  const auto sdk = [&](const char* lib) {
    return fs::is_regular_file(root / lib / "cmake" / "Paperboat" / "PaperboatConfig.cmake", ec);
  };
  if (const fs::path installed = install_root();
      !root.empty() && ((!installed.empty() && fs::equivalent(root, installed, ec)) ||
                        (!fs::exists(root / "engine" / "CMakeLists.txt", ec) && (sdk("lib") || sdk("lib64")))))
    return paperboat_home() / "toolkits";
  return root / "engine" / "toolkit";
}

fs::path toolkit_dir(const fs::path& root, std::string_view name) { return toolkits_dir(root) / std::string(name); }

namespace {
bool web_part_name(std::string_view n) {
  return !n.empty() && std::isalnum(static_cast<unsigned char>(n.front())) && std::ranges::all_of(n, [](char c) {
    return std::isalnum(static_cast<unsigned char>(c)) || c == '-' || c == '_';
  });
}
// "0.10.0" after "0.3.0": numbers by number, the rest as text
bool version_before(const std::string& a, const std::string& b) {
  std::size_t i = 0, j = 0;
  while (i < a.size() && j < b.size()) {
    if (std::isdigit(static_cast<unsigned char>(a[i])) && std::isdigit(static_cast<unsigned char>(b[j]))) {
      std::size_t ei = i, ej = j;
      while (ei < a.size() && std::isdigit(static_cast<unsigned char>(a[ei]))) ++ei;
      while (ej < b.size() && std::isdigit(static_cast<unsigned char>(b[ej]))) ++ej;
      const std::string_view x = std::string_view(a).substr(i, ei - i), y = std::string_view(b).substr(j, ej - j);
      const auto xs = x.find_first_not_of('0'), ys = y.find_first_not_of('0');
      const std::string_view xt = xs == std::string_view::npos ? "" : x.substr(xs),
                             yt = ys == std::string_view::npos ? "" : y.substr(ys);
      if (xt.size() != yt.size()) return xt.size() < yt.size();
      if (xt != yt) return xt < yt;
      i = ei, j = ej;
    } else {
      if (a[i] != b[j]) return a[i] < b[j];
      ++i, ++j;
    }
  }
  return a.size() - i < b.size() - j;
}
}  // namespace

std::vector<WebPart> web_parts(const fs::path& root) {
  std::map<std::string, WebPart> found;
  std::error_code ec;
  for (const auto& d : fs::directory_iterator(toolkits_dir(root), ec)) {
    const std::string name = d.path().filename().string();
    if (web_part_name(name) && fs::is_regular_file(d.path() / "web-dist" / "index.js", ec))
      found[name] = {name, d.path() / "web-dist", ""};
  }
  std::map<std::string, WebPart> built;  // module builds' (paperboat#452), for names not installed
  for (const auto& d : fs::directory_iterator(paperboat_home() / "web-parts", ec)) {
    const std::string folder = d.path().filename().string();
    const auto at = folder.find('@');
    if (at == std::string::npos) continue;
    const std::string name = folder.substr(0, at), version = folder.substr(at + 1);
    if (!web_part_name(name) || version.empty() || found.contains(name) ||
        !fs::is_regular_file(d.path() / "index.js", ec))
      continue;
    if (auto it = built.find(name); it == built.end() || version_before(it->second.version, version))
      built[name] = {name, d.path(), version};
  }
  found.merge(built);
  std::vector<WebPart> out;
  for (auto& [name, part] : found) out.push_back(std::move(part));
  return out;
}

fs::path web_part_dir(const fs::path& root, std::string_view name) {
  if (!web_part_name(name)) return {};
  for (const auto& p : web_parts(root))
    if (p.name == name) return p.dir;
  return {};
}

fs::path web_part_file(const fs::path& root, std::string_view name, std::string_view file) {
  if (file != "index.js" && file != "index.css") return {};
  const fs::path dir = web_part_dir(root, name);
  if (dir.empty()) return {};
  std::error_code ec;
  const fs::path at = fs::canonical(dir / std::string(file), ec);
  if (ec || !fs::is_regular_file(at, ec)) return {};
  for (const fs::path& base : {toolkits_dir(root), paperboat_home() / "web-parts"}) {
    std::error_code bec;
    const fs::path b = fs::canonical(base, bec);
    if (bec) continue;
    const fs::path rel = at.lexically_relative(b);
    if (!rel.empty() && *rel.begin() != ".." && rel.is_relative()) return at;
  }
  return {};
}

fs::path sdk_dir() {
  const fs::path exe = platform::exe_path();
  if (exe.empty()) return {};
  const fs::path prefix = exe.parent_path().parent_path();
  std::error_code ec;
  for (const char* lib : {"lib", "lib64"}) {
    if (const fs::path dir = prefix / lib / "cmake" / "Paperboat";
        fs::is_regular_file(dir / "PaperboatConfig.cmake", ec))
      return dir;
  }
  // Debian puts libraries in lib/<multiarch>.
  for (const auto& entry : fs::directory_iterator(prefix / "lib", ec)) {
    if (const fs::path dir = entry.path() / "cmake" / "Paperboat";
        fs::is_regular_file(dir / "PaperboatConfig.cmake", ec))
      return dir;
  }
  return {};
}

std::vector<ToolkitEntry> parse_toolkits_manifest(std::string_view toml_text) {
  toml::table doc;
  try {
    doc = toml::parse(toml_text);
  } catch (const toml::parse_error& err) {
    throw DescriptorError("toolkits.toml: " + std::string(err.description()));
  }
  std::vector<ToolkitEntry> out;
  const auto* arr = doc["toolkits"].as_array();
  if (!arr) return out;
  for (std::size_t i = 0; i < arr->size(); ++i) {
    const auto* tbl = (*arr)[i].as_table();
    if (!tbl) throw DescriptorError("toolkits[" + std::to_string(i) + "] must be a table");
    ToolkitEntry e;
    e.name = (*tbl)["name"].value_or(std::string{});
    e.repo = (*tbl)["repo"].value_or(std::string{});
    e.description = (*tbl)["description"].value_or(std::string{});
    if (const auto* blocks = (*tbl)["blocks"].as_array()) {
      for (const auto& b : *blocks) {
        if (auto v = b.value<std::string>()) e.blocks.push_back(*v);
      }
    }
    // Another optional toolkit this one links: installing this one installs that first.
    if (const auto* needed = (*tbl)["needs"].as_array()) {
      for (const auto& r : *needed) {
        if (auto v = r.value<std::string>()) e.needs.push_back(*v);
      }
    }
    if (const auto* commits = (*tbl)["commits"].as_table()) {
      for (const auto& [tag, sha] : *commits) {
        if (auto v = sha.value<std::string>()) e.commits.emplace(std::string(tag.str()), *v);
      }
    }
    // `repo` is a suggested source only: a user may install the toolkit from any repository
    // or local folder. The manifest is a catalog, not an installer.
    if (e.name.empty()) {
      throw DescriptorError("toolkits[" + std::to_string(i) + "]: needs name");
    }
    if (!valid_toolkit_name(e.name))
      throw DescriptorError("toolkits[" + std::to_string(i) + "]: '" + e.name +
                            "' isn't a toolkit name (a-z, 0-9 and -)");
    if ((*tbl)["kind"].value_or(std::string{"optional"}) == "base") continue;  // built in: list_toolkits' first entry
    out.push_back(std::move(e));
  }
  return out;
}

std::vector<ToolkitEntry> load_toolkits_manifest(const fs::path& manifest_path) {
  std::ifstream in(manifest_path);
  if (!in) throw DescriptorError("cannot open " + manifest_path.string());
  std::stringstream buffer;
  buffer << in.rdbuf();
  return parse_toolkits_manifest(buffer.str());
}

std::vector<std::string> load_toolkit_requirements(const fs::path& station_dir,
                                                   const std::vector<ToolkitEntry>& known) {
  if (station_dir.empty()) return {};
  std::set<std::string> known_names;
  for (const auto& k : known) {
    if (!k.builtin) known_names.insert(k.name);
  }

  // a built-in package (base, board, …) is never a toolkit to install, registry or none (#132)
  const auto packages = builtins().packages();
  std::vector<std::string> reqs;
  auto add = [&](const std::string& name) {
    if (name.empty() || name == "builtin" || name == "__all__" || std::ranges::find(packages, name) != packages.end())
      return;
    if (!known_names.empty() && !known_names.contains(name)) return;
    if (std::ranges::find(reqs, name) == reqs.end()) reqs.push_back(name);
  };
  // a name, or a list of names or {name} tables
  const auto add_all = [&](const toml::node* node) {
    if (!node) return;
    if (const auto* arr = node->as_array()) {
      for (const auto& item : *arr) {
        if (const auto s = item.value<std::string>()) add(*s);
        else if (const auto* t = item.as_table()) add((*t)["name"].value_or(std::string{}));
      }
    } else if (const auto s = node->value<std::string>()) {
      add(*s);
    }
  };

  // station.toml's `toolkits` (or `toolkit`), and its descriptor's name, as paperboat's `module toolkits` reads them too
  // (paperboat#392)
  std::string descriptor_name = "descriptor.toml";
  if (const fs::path p = station_dir / "station.toml"; fs::is_regular_file(p)) {
    try {
      const auto doc = toml::parse_file(p.string());
      add_all(doc["station"]["toolkits"].node());
      add_all(doc["station"]["toolkit"].node());
      descriptor_name = doc["station"]["descriptor"].value_or(descriptor_name);
    } catch (...) {
      // load_manifest reports a malformed station.toml
    }
  }

  for (const char* fname : {"toolkit_requirements.toml"}) {
    const fs::path p = station_dir / fname;
    if (!fs::is_regular_file(p)) continue;
    try {
      const auto doc = toml::parse_file(p.string());
      add_all(doc["toolkits"].node());
      add_all(doc["required"].node());
    } catch (...) {
      // Ignore malformed optional requirement files.
    }
  }

  const fs::path desc = station_dir / descriptor_name;
  if (fs::is_regular_file(desc)) {
    try {
      const auto doc = toml::parse_file(desc.string());
      if (const auto* imports = doc["import"].as_array()) {
        for (const auto& item : *imports) {
          if (const auto s = item.value<std::string>()) add(*s);
        }
      }
      for (const char* section : {"blocks", "objects"}) {
        if (const auto* list = doc[section].as_array()) {
          for (const auto& item : *list) {
            const auto* tbl = item.as_table();
            if (!tbl) continue;
            const std::string use = (*tbl)["use"].value_or(std::string{});
            const auto slash = use.find('/');
            if (slash != std::string::npos) add(use.substr(0, slash));
          }
        }
      }
    } catch (...) {
      // Descriptor syntax errors are reported by load_descriptor.
    }
  }
  return reqs;
}

std::vector<ToolkitEntry> list_toolkits(const fs::path& repo_root, const fs::path& station_dir, bool fetch_versions) {
  ToolkitEntry builtin_entry;
  builtin_entry.packages = builtins().packages();
  std::string pkg_list;
  for (const auto& p : builtin_entry.packages) {
    if (!pkg_list.empty()) pkg_list += ", ";
    pkg_list += p;
  }
  builtin_entry.name = "builtin";
  builtin_entry.builtin = true;
  builtin_entry.optional = false;
  builtin_entry.installed = true;
  builtin_entry.description = "Paperboat standard toolkit packages (" + pkg_list + ")";

  const fs::path root = repo_root.empty() ? find_repo_root(station_dir) : repo_root;
  std::string why;
  auto entries = root.empty() ? std::vector<ToolkitEntry>{} : registry_entries(root, &why);
  if (!why.empty()) {
    static std::once_flag said;
    std::call_once(said, [&] { std::cerr << "simplicial: " << why << '\n'; });
  }
  const auto reqs = load_toolkit_requirements(station_dir, entries);
  for (auto& e : entries) {
    const fs::path target = toolkit_dir(root, e.name);
    e.installed = ready(target);
    e.required = std::ranges::find(reqs, e.name) != reqs.end();
    if (e.installed) e.plugin = plugin_kind(target, e.name);
    if (e.installed) {
      e.version = read_marker_version(target);
      if (e.version.empty()) {
        try {
          const auto doc = toml::parse_file((target / "toolkit.toml").string());
          if (const auto v = doc["version"].value<std::string>()) {
            e.version = *v;
          }
        } catch (...) {
        }
      }
    }
    if (fetch_versions) {
      e.versions = list_releases(e);
      e.default_version = !e.versions.empty() ? e.versions.front() : "dev";
    }
  }
  entries.insert(entries.begin(), std::move(builtin_entry));
  return entries;
}

std::string toolkits_json(const std::vector<ToolkitEntry>& list, std::string_view busy_name,
                          std::string_view busy_state) {
  json arr = json::array();
  for (const auto& e : list) {
    json item = {{"name", e.name}, {"repo", e.repo}, {"installed", e.installed}, {"builtin", e.builtin}};
    if (!e.description.empty()) item["description"] = e.description;
    if (e.required) item["required"] = true;
    if (!e.version.empty()) item["version"] = e.version;
    if (!e.versions.empty()) item["versions"] = e.versions;
    if (!e.default_version.empty()) item["default"] = e.default_version;
    if (!e.plugin.empty()) item["plugin"] = e.plugin;
    if (!e.blocks.empty()) item["blocks"] = e.blocks;
    if (!e.packages.empty()) item["packages"] = e.packages;
    if (!busy_name.empty() && busy_name == e.name && !busy_state.empty()) item["busy"] = busy_state;
    arr.push_back(std::move(item));
  }
  return arr.dump();
}

// One toolkit's files on disk: the repository cloned (or the folder copied) into
// engine/toolkit/<name>. No build: install_toolkit() builds once after the whole set.
ToolkitResult install_files(const ToolkitEntry& entry, std::string_view requested_version, std::string_view source,
                            const fs::path& root, const ToolkitLog& log) {
  // The source is explicit (--repo/--path), an env override, or the manifest's suggestion.
  const std::string source_text = resolve_repo_url(entry, source);
  if (source_text.empty()) {
    std::string upper = entry.name;
    std::ranges::transform(upper, upper.begin(), [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
    return {false, "no source for toolkit \"" + entry.name +
                       "\": pass --repo <url> or --path <dir>, or set PAPERBOAT_TOOLKIT_REPO_" + upper};
  }
  const fs::path source_path(source_text);
  const bool local = fs::is_directory(source_path);
  const fs::path local_source = local ? fs::weakly_canonical(source_path) : fs::path{};

  // Resolve target version and git ref. No version asked: stay on the channel it is on (main stays
  // main); "latest" moves it to releases.
  std::string version = std::string(requested_version);
  if (version.empty() && read_marker_version(toolkit_dir(root, entry.name)) == "dev") version = "dev";
  if (version == "latest") version.clear();
  std::string git_ref;

  if (local) {
    // a folder from a package: `paperboat package install` says the version the toolkit has there (paperboat#362,
    // QA's N2), kept instead of "local" so the Toolkits dialog and the update check see it; only a plain version
    if (const char* given = std::getenv("PAPERBOAT_ADDON_VERSION"); version.empty() && given) {
      const std::string_view v(given);
      if (!v.empty() && v.size() <= 64 &&
          v.find_first_not_of("0123456789.+-abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ") ==
              std::string_view::npos &&
          parse_version(v))
        version = std::string(v);
    }
    version = version.empty() ? "local" : version;
    git_ref = "local";
  } else if (version.empty()) {
    ToolkitEntry probe = entry;
    probe.repo = source_text;
    const auto available = list_releases(probe, log);
    if (!available.empty()) {
      version = available.front();
      git_ref = "v" + version;
    } else if (source_text == entry.repo && !entry.commits.empty()) {
      // pinned, but no pinned tag can be fetched: never fall back to main, which no pin covers (#170)
      return {false, "no pinned release of toolkit \"" + entry.name + "\" can be fetched from " + source_text +
                         ": install --version dev to build its main branch"};
    } else {
      version = "dev";
      git_ref = "main";
    }
  } else if (version == "dev" || version == "main") {
    version = "dev";
    git_ref = "main";
  } else {
    // Validate tag exists or format
    git_ref = version.starts_with('v') ? version : "v" + version;
    version = version.starts_with('v') ? version.substr(1) : version;
  }

  if (log)
    log("info", "installing toolkit \"" + entry.name + "\" version " + version + " (" + git_ref + ") from " +
                    source_text + "…");

  const fs::path target_dir = toolkit_dir(root, entry.name);
  const fs::path stage_dir = toolkits_dir(root) / ".toolkit-cache" / ("stage-" + entry.name);
  std::error_code ec;
  fs::remove_all(stage_dir, ec);
  fs::create_directories(stage_dir.parent_path(), ec);

  std::string commit;
  if (local) {
    fs::copy(local_source, stage_dir, fs::copy_options::recursive | fs::copy_options::copy_symlinks, ec);
    if (ec) return {false, "cannot copy " + local_source.string() + ": " + ec.message()};
    commit = "local";
  } else {
    std::string last;
    std::vector<std::string> clone_cmd = {"git", "-c", "advice.detachedHead=false", "clone", "--depth", "1"};
    if (!git_ref.empty() && git_ref != "HEAD" && git_ref != "main") {  // "main": the default branch, whatever its name
      clone_cmd.push_back("--branch");
      clone_cmd.push_back(git_ref);
    }
    clone_cmd.push_back(source_text);
    clone_cmd.push_back(stage_dir.string());

    int clone_rc = run_cmd(clone_cmd, root, log, &last);
    if (clone_rc != 0 && (git_ref == "main" || git_ref == "dev")) {
      // Try master or default clone
      fs::remove_all(stage_dir, ec);
      clone_rc =
          run_cmd({"git", "-c", "advice.detachedHead=false", "clone", "--depth", "1", source_text, stage_dir.string()},
                  root, log, &last);
    } else if (clone_rc != 0 && git_ref.starts_with('v')) {
      // Try without 'v' prefix
      std::string fallback_ref = git_ref.substr(1);
      fs::remove_all(stage_dir, ec);
      clone_rc = run_cmd({"git", "-c", "advice.detachedHead=false", "clone", "--depth", "1", "--branch", fallback_ref,
                          source_text, stage_dir.string()},
                         root, log, &last);
      if (clone_rc == 0) git_ref = fallback_ref;
    }
    if (clone_rc != 0) {
      fs::remove_all(stage_dir, ec);
      return {false, "failed to clone " + source_text + " at ref " + git_ref + (last.empty() ? "" : ": " + last)};
    }

    run_cmd({"git", "-C", stage_dir.string(), "rev-parse", "HEAD"}, root, {}, nullptr, &commit);
    commit = trim_line(commit);
    if (auto why = pin_error(entry, source_text, git_ref, commit); !why.empty()) {
      fs::remove_all(stage_dir, ec);
      return {false, std::move(why)};
    }
  }

  // Backup existing install if present
  // checked before anything installed is moved: a refused update leaves the installed toolkit as it was
  if (const std::string out = link_out(stage_dir); !out.empty()) {
    fs::remove_all(stage_dir, ec);
    return {false, "\"" + entry.name + "\" links outside itself (" + out +
                       "), so it was not installed: it links outside its folder"};
  }
  const fs::path prev_backup = toolkits_dir(root) / ".toolkit-cache" / ("prev-" + entry.name);
  fs::remove_all(prev_backup, ec);
  if (fs::exists(target_dir)) {
    fs::rename(target_dir, prev_backup, ec);
  }

  const auto mat = materialize_toolkit(stage_dir, entry.name, target_dir);
  if (!mat.ok) {
    std::error_code restore_ec;
    fs::remove_all(target_dir, restore_ec);  // a partial copy; rename cannot replace it
    if (fs::exists(prev_backup)) fs::rename(prev_backup, target_dir, restore_ec);
    return mat;
  }
  fs::remove_all(prev_backup, ec);

  write_marker(target_dir, version, git_ref, commit);
  return {true, {}};
}

bool toolkit_outdated(const ToolkitEntry& entry, const fs::path& repo_root) {
  const fs::path root = repo_root.empty() ? find_repo_root() : repo_root;
  json m;
  try {
    std::ifstream in(toolkit_dir(root, entry.name) / ".paperboat-toolkit.json");
    m = json::parse(in);
  } catch (...) {
    return false;
  }
  const std::string version = m.value("version", "");
  // one from a folder (a package's, at its version since paperboat#362, or your own) has no release to move to: its
  // package updates it, never this repository's releases
  if (version == "local" || m.value("ref", "") == "local") return false;
  if (version != "dev") {
    const auto releases = list_releases(entry);
    const auto have = parse_version(version), best = releases.empty() ? std::nullopt : parse_version(releases.front());
    return have && best && *best > *have;
  }
  std::string out;  // a dev install tracks the default branch: outdated when it moved on
  if (run_cmd({"git", "ls-remote", resolve_repo_url(entry, {}), "HEAD"}, root, {}, nullptr, &out) != 0) return false;
  return !out.empty() && out.rfind(m.value("commit", ""), 0) != 0;
}

namespace {

// `name` as a command a shell would run: an absolute path as it is, else an executable file in a folder of the PATH.
bool runnable(const std::string& name) {
  std::error_code ec;
  const auto exec = [&](const fs::path& f) {
    return fs::is_regular_file(f, ec) && (fs::status(f, ec).permissions() & fs::perms::owner_exec) != fs::perms::none;
  };
  if (fs::path(name).is_absolute()) return exec(name);
  const char* path = std::getenv("PATH");
  if (!path) return false;
  std::istringstream dirs(path);
#ifdef _WIN32
  constexpr char sep = ';';
#else
  constexpr char sep = ':';
#endif
  for (std::string dir; std::getline(dirs, dir, sep);)
    if (!dir.empty() && exec(fs::path(dir) / name)) return true;
  return false;
}

}  // namespace

std::vector<std::string> plugin_configure_flags(const std::vector<std::string>& toolkits) {
  // A toolkit with a dependency it uses when found (`option(PAPERBOAT_WITH_OPENCV ... ${OpenCV_FOUND})`) keeps that
  // answer in the build folder's cache: configured once without OpenCV, it stayed off after OpenCV was installed, and
  // the install failed the same way for ever (#362). Installing it asks for it, each time, so a dependency not found
  // fails the configure and says so.
  std::vector<std::string> flags;
  for (const auto& n : toolkits) {
    std::string flag = n;
    for (char& c : flag) c = c == '-' ? '_' : static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    flags.push_back("-DPAPERBOAT_WITH_" + flag + "=ON");
  }
  return flags;
}

// Asked before an install writes anything, so a missing tool is named up front and no half-installed toolkit is left
// listed as installed (paperboat#444). The plugin is still built on the host: the scratchpad and Python and Julia
// stations load it; a C++ station links the toolkit in its module from Paperboat's build image (paperboat#392) and
// needs neither tool.
std::string plugin_build_tools_missing(const std::string& cmake) {
  std::vector<std::string> missing;
  if (!runnable(cmake)) missing.emplace_back("CMake (cmake)");
  const char* cxx = std::getenv("CXX");
  const bool compiler = cxx && *cxx ? runnable(std::string(cxx).substr(0, std::string(cxx).find(' ')))
                                    : runnable("c++") || runnable("g++") || runnable("clang++");
  if (!compiler)
    missing.emplace_back(cxx && *cxx ? "a C++ compiler (CXX is " + std::string(cxx) + ")"
                                     : "a C++ compiler (c++, g++ or clang++)");
  std::string out;
  for (const auto& m : missing) out += (out.empty() ? "" : " and ") + m;
  return out;
}

std::string plugin_build_tools_command(bool cmake, bool compiler, std::string_view system,
                                       std::string_view os_release) {
  if (!cmake && !compiler) return {};
  if (system.empty()) {
#if defined(_WIN32)
    system = "windows";
#elif defined(__APPLE__)
    system = "macos";
#else
    system = "linux";
#endif
  }
  if (system == "macos") {
    if (!cmake) return "xcode-select --install";
    return compiler ? "xcode-select --install, then brew install cmake" : "brew install cmake";
  }
  const std::string vs =
      "Visual Studio Build Tools with \"Desktop development with C++\" (winget install Microsoft.VisualStudio.2022.BuildTools)";
  if (system == "windows")
    return cmake ? "winget install Kitware.CMake" + (compiler ? ", then " + vs : std::string()) : vs;
  // Linux: the package manager of the distribution or the one it is like (ID, then ID_LIKE)
  std::string text(os_release);
  if (text.empty()) {
    std::ifstream in("/etc/os-release");
    text.assign(std::istreambuf_iterator<char>(in), {});
  }
  std::vector<std::string> ids;
  for (const char* key : {"ID=", "ID_LIKE="}) {
    std::istringstream lines(text);
    for (std::string line; std::getline(lines, line);) {
      if (!line.starts_with(key)) continue;
      std::string v = line.substr(std::string_view(key).size());
      std::erase(v, '"');
      std::istringstream words(v);
      for (std::string w; words >> w;) ids.push_back(w);
    }
  }
  const auto command = [&](const std::string& install, const char* cmake_pkg, const char* cxx_pkg) {
    return install + (cmake ? std::string(" ") + cmake_pkg : "") + (compiler ? std::string(" ") + cxx_pkg : "");
  };
  for (const auto& id : ids) {
    if (id == "fedora" || id == "rhel" || id == "centos") return command("sudo dnf install", "cmake", "gcc-c++");
    if (id == "debian" || id == "ubuntu") return command("sudo apt install", "cmake", "g++");
    if (id == "suse" || id == "opensuse" || id.starts_with("opensuse-"))
      return command("sudo zypper install", "cmake", "gcc-c++");
    if (id == "arch") return command("sudo pacman -S", "cmake", "gcc");
    if (id == "alpine") return command("sudo apk add", "cmake", "g++");
  }
  return command("sudo dnf install", "cmake", "gcc-c++") + " (Fedora), " + command("sudo apt install", "cmake", "g++") +
         " (Debian, Ubuntu), or your system's packages for " +
         (cmake && compiler ? "CMake and a C++ compiler"
          : cmake           ? "CMake"
                            : "a C++ compiler");
}

namespace {

// An installed paperboat (no engine sources): build `entry` as a plugin, libpaperboat_plugin_<name> in
// <toolkit>/lib, against the installed SDK, with the toolkits it requires built in beside it. Also
// writes <toolkit>/lib/paperboat-toolkit.cmake, which PaperboatConfig.cmake includes so a C++ station
// can link paperboat::toolkit_<name> (pb#354).
ToolkitResult build_plugin(const ToolkitEntry& entry, const std::vector<ToolkitEntry>& entries, const fs::path& root,
                           const ToolkitLog& log) {
  const fs::path sdk = sdk_dir();
  if (sdk.empty()) return {false, "no paperboat SDK next to this binary (lib/cmake/Paperboat): reinstall paperboat"};
  // The toolkit and everything it requires, requirements first.
  std::vector<std::string> chain;
  std::function<void(const std::string&)> add = [&](const std::string& n) {
    if (std::ranges::find(chain, n) != chain.end()) return;
    if (const ToolkitEntry* e = find_entry(entries, n))
      for (const auto& req : e->needs) add(req);
    chain.push_back(n);
  };
  add(entry.name);

  const fs::path dir = toolkit_dir(root, entry.name);
  const fs::path project = toolkits_dir(root) / ".build" / entry.name;
  std::error_code ec;
  fs::create_directories(project, ec);
  const auto quoted = [](const fs::path& p) { return "\"" + p.generic_string() + "\""; };
  {
    std::ofstream cm(project / "CMakeLists.txt");
    cm << "# Generated by `simplicial toolkit install " << entry.name << "`: the toolkit as a plugin.\n"
       << "cmake_minimum_required(VERSION 3.24)\n"
       << "project(paperboat_plugin_" << entry.name << " C CXX)\n"
       << "set(PAPERBOAT_NO_INSTALLED_TOOLKITS ON)  # built from their sources below\n"
       << "find_package(Paperboat REQUIRED CONFIG)\n"
       << "set(CMAKE_POSITION_INDEPENDENT_CODE ON)\n"
       << "set(PAPERBOAT_BUILD_TESTS OFF)\n"
       << "set(CMAKE_FIND_PACKAGE_TARGETS_GLOBAL ON)  # a toolkit's dependencies, seen from here\n"
       << "add_library(paperboat_warnings INTERFACE)  # what a toolkit links inside the engine build\n"
       << "target_link_libraries(paperboat_warnings INTERFACE paperboat::warnings)\n";
    for (const auto& n : chain) cm << "add_subdirectory(" << quoted(toolkit_dir(root, n)) << " toolkit/" << n << ")\n";
    std::string reqs;
    for (const auto& n : chain)
      if (n != entry.name) reqs += ";paperboat::toolkit_" + n;
    const std::string tk = "paperboat_toolkit_" + entry.name, plugin = "paperboat_plugin_" + entry.name;
    cm << "add_library(" << plugin << " SHARED plugin.cpp)\n"
       << "target_link_libraries(" << plugin << " PRIVATE " << tk << ")\n"
       << "set_target_properties(" << plugin << " PROPERTIES LIBRARY_OUTPUT_DIRECTORY " << quoted(dir / "lib")
       << " RUNTIME_OUTPUT_DIRECTORY " << quoted(dir / "lib")
       << ")\n"
       // The package a station links (PaperboatConfig includes it): the plugin, the toolkit's headers, and the
       // imported libraries it uses (OpenCV for opencv), which a station including its header needs too.
       << "set(_incs \"\")\nset(_libs \"\")\n"
       << "get_target_property(_ll " << tk << " LINK_LIBRARIES)\nget_target_property(_il " << tk
       << " INTERFACE_LINK_LIBRARIES)\n"
       << "foreach(_l IN LISTS _ll _il)\n"
       << "  string(REGEX REPLACE \"^\\\\$<LINK_ONLY:(.*)>$\" \"\\\\1\" _l \"${_l}\")\n"
       << "  if(TARGET \"${_l}\" AND NOT _l MATCHES \"^paperboat\")\n"
       << "    get_target_property(_imported \"${_l}\" IMPORTED)\n    get_target_property(_type \"${_l}\" TYPE)\n"
       << "    if(_imported)\n      list(APPEND _incs \"$<TARGET_PROPERTY:${_l},INTERFACE_INCLUDE_DIRECTORIES>\")\n"
       << "      if(NOT _type STREQUAL \"INTERFACE_LIBRARY\")\n        list(APPEND _libs \"$<TARGET_FILE:${_l}>\")\n      endif()\n"
       << "    endif()\n  endif()\nendforeach()\n"
       << "list(REMOVE_DUPLICATES _incs)\nlist(REMOVE_DUPLICATES _libs)\nlist(JOIN _incs \";\" _incs)\nlist(JOIN _libs \";\" _libs)\n"
       << "file(GENERATE OUTPUT " << quoted(dir / "lib" / "paperboat-toolkit.cmake")
       << " CONTENT \"if(NOT TARGET paperboat::toolkit_" << entry.name << ")\n  add_library(paperboat::toolkit_"
       << entry.name << " SHARED IMPORTED)\n"
       << "  set_target_properties(paperboat::toolkit_" << entry.name
       << " PROPERTIES IMPORTED_LOCATION \\\"$<TARGET_FILE:" << plugin << ">\\\"\n"
       << "    INTERFACE_INCLUDE_DIRECTORIES \\\"" << (dir / "include").generic_string() << ";${_incs}\\\"\n"
       << "    INTERFACE_LINK_LIBRARIES \\\"paperboat::toolkit" << reqs << ";${_libs}\\\")\nendif()\n\")\n";
    std::ofstream(project / "plugin.cpp")
        << "#include <paperboat/toolkit/plugin.hpp>\n#include <paperboat/toolkit/" << entry.name
        << ".hpp>\nPAPERBOAT_TOOLKIT_PLUGIN(paperboat::toolkit::" << entry.name << "::register_" << entry.name << ")\n";
  }
  const fs::path bld = project / "build";
  const std::string cmake = platform::cmake_command(bld);
  std::string last;
  if (log) log("info", "building toolkit \"" + entry.name + "\" as a plugin…");
  std::vector<std::string> configure = {cmake,
                                        "-S",
                                        project.string(),
                                        "-B",
                                        bld.string(),
                                        "-DCMAKE_BUILD_TYPE=Release",
                                        "-DPaperboat_DIR=" + sdk.string()};
  for (auto& flag : plugin_configure_flags(chain)) configure.push_back(std::move(flag));
  if (!fs::exists(bld / "CMakeCache.txt") && run_cmd({"ninja", "--version"}, project, {}) == 0)
    configure.push_back("-GNinja");
  // Quiet unless it fails; then the end of its output, which names the error.
  const auto tail = [](const std::string& out) {
    std::size_t from = out.size();
    for (int lines = 0; from > 0 && lines < 15; ++lines) {
      const auto nl = out.rfind('\n', from - 1);
      from = nl == std::string::npos ? 0 : nl;
    }
    return out.substr(from);
  };
  std::string out;
  if (run_cmd(configure, project, {}, &last, &out) != 0) return {false, "cmake configure failed:\n" + tail(out)};
  if (run_cmd({cmake, "--build", bld.string(), "--parallel"}, project, {}, &last, &out) != 0)
    return {false, "cmake build failed:\n" + tail(out)};

  return {true, "built"};
}

// A toolkit's web part (web/index.ts(x), or <block>/web/index.ts(x)) bundled into <toolkit>/web-dist as
// one ES module that `paperboat start` serves and the web app imports at startup, with React and the
// UI kit (@paperboatlab/ui) left to the app: an installed toolkit has no node_modules to bundle them from (pb#353). Needs Node's npx; without it the blocks work and only their instruments are missing.
void bundle_web(const ToolkitEntry& entry, const fs::path& root, const ToolkitLog& log) {
  const fs::path dir = toolkit_dir(root, entry.name);
  std::error_code ec;
  std::vector<fs::path> parts;
  for (fs::recursive_directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
    const std::string n = it->path().filename().string();
    if (it->is_directory(ec) && (n == "node_modules" || n == "lib" || n == "web-dist" || n.starts_with("."))) {
      it.disable_recursion_pending();
    } else if ((n == "index.ts" || n == "index.tsx") && it->path().parent_path().filename() == "web") {
      parts.push_back(it->path());
    }
  }
  fs::remove_all(dir / "web-dist", ec);
  if (parts.empty()) return;
  const fs::path entry_file = dir / ".web-entry.ts";
  {
    std::ofstream out(entry_file);
    for (std::size_t i = 0; i < parts.size(); ++i)
      out << "import * as m" << i << " from \"./" << fs::relative(parts[i], dir).generic_string() << "\";\n";
    out << "export function register(host: unknown) {\n  for (const m of [";
    for (std::size_t i = 0; i < parts.size(); ++i) out << (i ? ", " : "") << "m" << i;
    out << "] as { register?: (h: unknown) => void }[]) m.register?.(host);\n}\n";
  }
  std::string out;
  const int rc = run_cmd({"npx", "--yes", "esbuild@0.25.12", entry_file.string(), "--bundle", "--format=esm",
                          "--jsx=automatic", "--minify", "--log-level=error", "--external:react",
                          "--external:react/jsx-runtime", "--external:react-dom", "--external:@paperboatlab/ui",
                          "--external:@paperboatlab/ui/*", "--outfile=" + (dir / "web-dist" / "index.js").string()},
                         dir, {}, nullptr, &out);
  fs::remove(entry_file, ec);
  if (rc != 0 && log)
    log("warn",
        "toolkit \"" + entry.name +
            "\": its web part did not bundle; its blocks work, its instruments will not show: " + trim_line(out));
}

}  // namespace

ToolkitResult install_toolkit(std::string_view name, std::string_view requested_version, const fs::path& repo_root,
                              const HostBuild& host, const ToolkitLog& log, std::string_view source,
                              const fs::path& plugin_file) {
  const auto one = lock_install();
  if (name == "builtin") {
    return {false, "cannot install built-in toolkit"};
  }
  const fs::path root = repo_root.empty() ? find_repo_root() : repo_root;
  if (root.empty()) return {false, "cannot find the engine's root (engine/toolkit)"};
  const InstallFileLock across(toolkits_dir(root), log);
  if (across.timed_out()) return {false, kInstallBusy};
  std::string why;
  const auto entries = registry_entries(root, &why, true);
  const ToolkitEntry* entry = find_entry(entries, name);
  if (!entry) return {false, why.empty() ? "unknown toolkit \"" + std::string(name) + "\"" : why};
  if (entry->builtin) return {false, "cannot install built-in toolkit"};
  // A checkout compiles toolkits into its engine; an installed paperboat builds each as a plugin (pb#354).
  const bool checkout = toolkits_dir(root) == root / "engine" / "toolkit";
#ifdef _WIN32
  // A plugin needs the engine as shared libraries; the Windows build is static for now (#222).
  if (!checkout && host.source_dir.empty())
    return {
        false,
        "toolkits install as plugins on Linux and macOS; on Windows they need paperboat built from source for now (#222)"};
#endif

  // Its WebAssembly plugin (simplicial#412), given or as paperboat passed it: loaded once here, so a file that isn't
  // one is refused before anything is written. A checkout compiles the toolkit in, and a build without Wasmtime
  // can't run it: both build as before.
  fs::path plugin = plugin_file;
  if (const char* given = std::getenv("PAPERBOAT_ADDON_PLUGIN"); plugin.empty() && given && *given) plugin = given;
  if (!plugin.empty() && checkout) {
    if (log)
      log("info", "toolkit \"" + entry->name +
                      "\": this Simplicial compiles its toolkits in, so its WebAssembly plugin is not used");
    plugin.clear();
  } else if (!plugin.empty() && !wasm_plugins_available()) {
    if (log)
      log("warn", "toolkit \"" + entry->name +
                      "\": this Simplicial has no WebAssembly runtime, so it builds the native plugin instead");
    plugin.clear();
  }
  if (!plugin.empty()) {
    std::error_code pec;
    if (!fs::is_regular_file(plugin, pec))
      return {false,
              "toolkit \"" + entry->name + "\" was not installed: its plugin " + plugin.string() + " is not a file"};
    std::vector<std::string> blocks;
    try {
      blocks = check_wasm_plugin(plugin);
    } catch (const std::exception& e) {
      return {false, "toolkit \"" + entry->name + "\" was not installed: its plugin " + plugin.filename().string() +
                         ": " + e.what()};
    }
    // its blocks are this toolkit's (<name>/<block>): another toolkit's plugin, given by mistake, isn't installed as this one
    const std::string own = entry->name + "/";
    if (const auto other = std::ranges::find_if(blocks, [&](const std::string& b) { return !b.starts_with(own); });
        other != blocks.end())
      return {false, "toolkit \"" + entry->name + "\" was not installed: its plugin " + plugin.filename().string() +
                         " has the block " + *other + ", not one of " + own + "…: it is another toolkit's"};
  }
  const auto from_module = [&](const ToolkitEntry& e) { return !plugin.empty() && e.name == entry->name; };

  // The toolkit and what it requires, each requirement first: control cannot be built without
  // optimization, and asking for that build step by hand is a trap.
  const auto installed = [&](const ToolkitEntry& e) { return ready(toolkit_dir(root, e.name)); };
  std::vector<const ToolkitEntry*> order;
  std::set<std::string> seen;
  std::string error;
  std::function<void(const ToolkitEntry&)> add = [&](const ToolkitEntry& e) {
    if (!error.empty() || seen.contains(e.name)) return;
    seen.insert(e.name);
    for (const auto& req : e.needs) {
      const ToolkitEntry* dependency = find_entry(entries, req);
      if (!dependency) {
        error = "toolkit \"" + e.name + "\" requires \"" + req + "\", which the toolkit registry does not list";
        return;
      }
      if (!dependency->builtin && !installed(*dependency)) add(*dependency);
      if (!error.empty()) return;
    }
    if (e.name != name && installed(e)) return;  // already on disk: leave it as it is
    order.push_back(&e);
  };
  add(*entry);
  if (!error.empty()) return {false, error};

  // An installed paperboat builds each one as a plugin with the host's CMake: say what is missing before writing anything
  const auto to_build = std::ranges::find_if(order, [&](const ToolkitEntry* e) { return !from_module(*e); });
  if (!checkout && host.source_dir.empty() && !host.skip_rebuild && to_build != order.end()) {
    if (const std::string missing = plugin_build_tools_missing(
            platform::cmake_command(toolkits_dir(root) / ".build" / (*to_build)->name / "build"));
        !missing.empty())
      return {
          false,
          "toolkit \"" + std::string(name) + "\" was not installed: it is built here as a plugin, which needs " +
              missing + ", not found on this computer. Install " +
              (missing.find(" and ") != std::string::npos ? "them" : "it") + ": " +
              plugin_build_tools_command(missing.starts_with("CMake"), missing.find("compiler") != std::string::npos) +
              "; then install the toolkit again. The plugin gives its blocks to the scratchpad and to Python and Julia "
              "stations; a C++ station gets the toolkit from Paperboat's build image and needs neither"};
  }

  std::string names;
  for (const ToolkitEntry* e : order) {
    const bool asked = e->name == name;
    const auto res = install_files(*e, asked ? requested_version : std::string_view{},
                                   asked ? source : std::string_view{}, root, log);
    if (!res.ok) return res;
    std::ofstream(toolkit_dir(root, e->name) / kInstalling) << "the build has not finished\n";
    if (from_module(*e)) {
      // a new folder each install (install_files), so no native library of an older install is left beside it
      const fs::path lib = toolkit_dir(root, e->name) / "lib";
      std::error_code cec;
      fs::create_directories(lib, cec);
      fs::copy_file(plugin, lib / (e->name + ".plugin.wasm"), fs::copy_options::overwrite_existing, cec);
      if (cec)
        return {false,
                "toolkit \"" + e->name + "\": cannot copy its plugin into " + lib.string() + ": " + cec.message()};
      if (log) log("info", "toolkit \"" + e->name + "\": its WebAssembly plugin installed; nothing to build");
    }
    if (!names.empty()) names += ", ";
    names += e->name;
  }

  if (checkout || !host.source_dir.empty()) {
    const auto rb = rebuild_host(host, root, log);
    if (!rb.ok) {
      return {false, "toolkit" + std::string(order.size() > 1 ? "s " : " ") + names +
                         " installed but rebuild failed: " + rb.message};
    }
  } else if (!host.skip_rebuild) {
    // Each one installed now, then every installed toolkit built on one of them (control carries
    // optimization's code), so none keeps an old copy.
    std::set<std::string> rebuilt;
    std::vector<const ToolkitEntry*> todo(order.begin(), order.end());
    for (std::size_t i = 0; i < todo.size(); ++i) {
      if (!rebuilt.insert(todo[i]->name).second) continue;
      // a WebAssembly plugin carries what it requires inside it: nothing to build, now or when a requirement changes
      if (!from_module(*todo[i]) && plugin_kind(toolkit_dir(root, todo[i]->name), todo[i]->name) != "wasm")
        if (const auto r = build_plugin(*todo[i], entries, root, log); !r.ok)
          return {false, "toolkit \"" + todo[i]->name + "\" installed but its plugin did not build: " + r.message};
      bundle_web(*todo[i], root, log);
      for (const auto& other : entries)
        if (installed(other) && std::ranges::find(other.needs, todo[i]->name) != other.needs.end())
          todo.push_back(&other);
    }
  }

  std::error_code done_ec;
  for (const ToolkitEntry* e : order) fs::remove(toolkit_dir(root, e->name) / kInstalling, done_ec);
  const std::string msg =
      "installed toolkit" + std::string(order.size() > 1 ? "s " : " ") + names + "; restart station to load changes";
  if (log) log("info", msg);
  return {true, msg};
}

ToolkitResult uninstall_toolkit(std::string_view name, const fs::path& repo_root, const HostBuild& host,
                                const ToolkitLog& log) {
  const auto one = lock_install();
  if (name == "builtin") {
    return {false, "cannot uninstall built-in toolkit"};
  }
  const fs::path root = repo_root.empty() ? find_repo_root() : repo_root;
  if (root.empty()) return {false, "cannot find the engine's root (engine/toolkit)"};
  const InstallFileLock across(toolkits_dir(root), log);
  if (across.timed_out()) return {false, kInstallBusy};
  std::string why;
  const auto entries = registry_entries(root, &why, true);
  const ToolkitEntry* entry = find_entry(entries, name);
  if (!entry) return {false, why.empty() ? "unknown toolkit \"" + std::string(name) + "\"" : why};
  if (entry->builtin) return {false, "cannot uninstall built-in toolkit"};

  const fs::path target_dir = toolkit_dir(root, entry->name);
  if (!fs::exists(target_dir)) {
    if (log) log("info", "toolkit \"" + entry->name + "\" is not installed");
    return {true, "toolkit \"" + entry->name + "\" is not installed"};
  }

  // One that another installed toolkit requires goes last: the build would fail without it.
  for (const auto& other : entries) {
    if (other.name == entry->name || other.builtin) continue;
    if (std::ranges::find(other.needs, entry->name) == other.needs.end()) continue;
    if (fs::is_regular_file(toolkit_dir(root, other.name) / "toolkit.toml"))
      return {false, "toolkit \"" + entry->name + "\" is required by \"" + other.name + "\": uninstall that first"};
  }

  if (log) log("info", "uninstalling toolkit \"" + entry->name + "\"…");
  std::error_code ec;
  fs::remove_all(target_dir, ec);
  if (ec) return {false, "failed to remove " + target_dir.string() + ": " + ec.message()};
  fs::remove_all(toolkits_dir(root) / ".build" / entry->name, ec);  // its plugin build, on an installed paperboat

  const auto rb = rebuild_host(host, root, log);
  if (!rb.ok) return rb;

  const std::string msg = "uninstalled toolkit \"" + entry->name + "\"";
  if (log) log("info", msg);
  return {true, msg};
}

std::vector<std::string> list_toolkit_versions(std::string_view name, const fs::path& repo_root) {
  const fs::path root = repo_root.empty() ? find_repo_root() : repo_root;
  if (root.empty()) return {};
  const auto entries = registry_entries(root, nullptr, true);
  const ToolkitEntry* entry = find_entry(entries, name);
  if (!entry) return {};

  const std::string repo_url = resolve_repo_url(*entry, {});
  if (repo_url.empty()) return {};

  std::vector<std::string> versions;
  std::string out;
  if (run_cmd({"git", "ls-remote", "--tags", repo_url}, {}, {}, nullptr, &out) != 0) return {};
  std::istringstream lines(out);
  for (std::string raw; std::getline(lines, raw);) {
    const std::string line = trim_line(raw);
    const std::string marker = "refs/tags/";
    auto pos = line.find(marker);
    if (pos == std::string::npos) continue;
    std::string tag = line.substr(pos + marker.size());
    if (tag.ends_with("^{}")) tag.resize(tag.size() - 3);
    if (!tag.empty() && std::ranges::find(versions, tag) == versions.end()) {
      versions.push_back(std::move(tag));
    }
  }
  // Newest first (the launcher offers the first): by SemVer, so v0.1.10
  // sorts above v0.1.2; tags that aren't versions go last, by name.
  std::ranges::sort(versions, [](const std::string& a, const std::string& b) {
    const auto va = parse_version(a), vb = parse_version(b);
    if (va && vb) return *va > *vb;
    if (va || vb) return va.has_value();
    return a < b;
  });
  return versions;
}

ToolkitInspectResult inspect_toolkit(std::string_view name, const Registry& registry, const fs::path& repo_root) {
  ToolkitInspectResult res;
  auto collect_package = [&](std::string_view pkg) {
    for (const auto* st : registry.objects(pkg)) {
      res.station_blocks.push_back({st->name, st->def.label, st->def.description});
    }
    for (const auto* t : registry.package(pkg)) {
      if (t->abstract) continue;
      if (!t->def.instrument.empty()) {
        res.board_instruments.push_back({t->name, t->def.label, t->def.instrument, t->def.description});
      } else {
        res.flow_blocks.push_back({t->name, t->def.label, t->def.description});
      }
    }
  };

  if (name == "builtin") {
    res.name = "builtin";
    res.builtin = true;
    res.installed = true;
    res.found = true;
    for (const auto& pkg : builtins().packages()) {
      collect_package(pkg);
    }
    return res;
  }

  const auto builtin_pkgs = builtins().packages();
  if (std::ranges::find(builtin_pkgs, name) != builtin_pkgs.end()) {
    res.name = std::string(name);
    res.builtin = true;
    res.installed = true;
    res.found = true;
    collect_package(name);
    return res;
  }

  const auto all_toolkits = list_toolkits(repo_root);
  if (const auto* entry = find_entry(all_toolkits, name)) {
    res.name = entry->name;
    res.builtin = entry->builtin;
    res.installed = entry->installed || !registry.package(name).empty() || !registry.objects(name).empty();
    res.found = true;
    collect_package(name);
    return res;
  }

  const auto reg_pkgs = registry.packages();
  if (std::ranges::find(reg_pkgs, name) != reg_pkgs.end()) {
    res.name = std::string(name);
    res.builtin = false;
    res.installed = true;
    res.found = true;
    collect_package(name);
    return res;
  }

  return res;
}

std::string toolkit_inspect_json(const ToolkitInspectResult& res) {
  json st_arr = json::array();
  for (const auto& b : res.station_blocks) {
    st_arr.push_back({{"type", b.type}, {"label", b.label}, {"description", b.description}});
  }
  json fl_arr = json::array();
  for (const auto& b : res.flow_blocks) {
    fl_arr.push_back({{"type", b.type}, {"label", b.label}, {"description", b.description}});
  }
  json in_arr = json::array();
  for (const auto& i : res.board_instruments) {
    in_arr.push_back(
        {{"type", i.type}, {"label", i.label}, {"instrument", i.instrument}, {"description", i.description}});
  }
  json doc = {
      {"name", res.name},
      {"builtin", res.builtin},
      {"installed", res.installed},
      {"station_blocks", std::move(st_arr)},
      {"flow_blocks", std::move(fl_arr)},
      {"board_instruments", std::move(in_arr)},
  };
  return doc.dump(2);
}

std::string toolkit_inspect_text(const ToolkitInspectResult& res) {
  std::ostringstream out;
  out << "Toolkit: " << res.name << " (" << (res.builtin ? "built-in" : (res.installed ? "installed" : "not installed"))
      << ")\n";

  out << "\nStation blocks (" << res.station_blocks.size() << "):\n";
  if (res.station_blocks.empty()) {
    out << "  (none)\n";
  } else {
    for (const auto& b : res.station_blocks) {
      out << "  " << b.type << "\t" << b.label;
      if (!b.description.empty()) out << "\t" << b.description;
      out << "\n";
    }
  }

  out << "\nFlow blocks (" << res.flow_blocks.size() << "):\n";
  if (res.flow_blocks.empty()) {
    out << "  (none)\n";
  } else {
    for (const auto& b : res.flow_blocks) {
      out << "  " << b.type << "\t" << b.label;
      if (!b.description.empty()) out << "\t" << b.description;
      out << "\n";
    }
  }

  out << "\nBoard instruments (" << res.board_instruments.size() << "):\n";
  if (res.board_instruments.empty()) {
    out << "  (none)\n";
  } else {
    for (const auto& i : res.board_instruments) {
      out << "  " << i.type << "\t" << i.label << " [" << i.instrument << "]";
      if (!i.description.empty()) out << "\t" << i.description;
      out << "\n";
    }
  }

  return out.str();
}

}  // namespace paperboat::toolkit
