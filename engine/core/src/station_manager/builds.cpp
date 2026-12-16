// StationManager, c++ stations: their build, the station host and its command, the FMU refusal, Paperboat's version.

#include "common.hpp"

namespace paperboat::core {

using namespace station_manager_detail;

bool StationManager::needs_rebuild(const fs::path& station_dir, const fs::path& build_dir) {
  const fs::path bdir = build_dir.empty() ? examples::build_dir(station_dir) : build_dir;
  const fs::path stamp_file = bdir / ".paperboat-build.stamp";

  if (!fs::exists(bdir / "CMakeCache.txt") || !fs::is_regular_file(stamp_file)) {
    return true;
  }

  const fs::path bin = built_binary(bdir);
  if (bin.empty()) return true;
  std::error_code ec;
  const auto bin_time = fs::last_write_time(bin, ec);

  auto stamp_time = fs::last_write_time(stamp_file, ec);
  if (stamp_time > bin_time) stamp_time = bin_time;

  // Scan sources for changes
  auto check_newer = [&](const fs::path& p) {
    if (fs::exists(p) && fs::last_write_time(p, ec) > stamp_time) return true;
    return false;
  };

  if (check_newer(station_dir / "CMakeLists.txt")) return true;
  if (check_newer(station_dir / "descriptor.toml")) return true;
  if (check_newer(station_dir / "station.toml")) return true;

  for (const auto& entry : fs::recursive_directory_iterator(station_dir, ec)) {
    if (!entry.is_regular_file()) continue;
    const auto& p = entry.path();
    const auto rel = p.lexically_relative(station_dir);
    if (!rel.empty() && *rel.begin() == "build") continue;
    auto ext = p.extension().string();
    if (ext == ".cpp" || ext == ".hpp" || ext == ".h" || ext == ".toml") {
      if (fs::last_write_time(p, ec) > stamp_time) return true;
    }
  }

  return false;
}

fs::path StationManager::scratchpad_binary(const fs::path& root) {
  if (!root.empty()) {
    if (auto b = built_binary(root / "engine" / "build" / "scratchpad"); !b.empty()) return b;
  }
  std::error_code ec;
  if (const fs::path exe = platform::exe_path(); !exe.empty()) {
    const fs::path installed = exe.parent_path() /
#ifdef _WIN32
                               "paperboat-scratchpad.exe";
#else
                               "paperboat-scratchpad";
#endif
    if (fs::is_regular_file(installed, ec)) return installed;
  }
  return {};
}

bool StationManager::ensure_built(const fs::path& station_dir, bool clean, bool verbose, std::string* error_msg,
                                  double* elapsed_seconds,
                                  const std::function<void(std::string_view stage)>& on_stage) {
  auto start_time = std::chrono::steady_clock::now();
  const auto stage = [&](std::string_view what) {
    if (on_stage) on_stage(what);
  };
  // One build at a time: a toolkit install may be rebuilding the same folder (and vice versa).
  const auto build_guard = toolkit::lock_build();
  fs::path root = toolkit::find_repo_root(station_dir);
  if (root.empty()) {
    root = toolkit::find_repo_root();
  }

  if (station_dir.filename() == "scratchpad" && !root.empty() &&
      fs::is_regular_file(root / "engine" / "CMakeLists.txt")) {
    const fs::path engine_build = root / "engine" / "build";
    const fs::path bin = scratchpad_binary(root);
    std::error_code ec;
    bool needs_build = clean || bin.empty();
    if (!needs_build) {
      const auto bin_time = fs::last_write_time(bin, ec);
      for (const auto& entry : fs::recursive_directory_iterator(station_dir, ec)) {
        if (entry.is_regular_file() && fs::last_write_time(entry.path(), ec) > bin_time) {
          needs_build = true;
          break;
        }
      }
    }
    if (!needs_build) {
      if (verbose) std::cout << "[build] scratchpad up to date (skipped)" << std::endl;
      if (elapsed_seconds) *elapsed_seconds = seconds_since(start_time);
      return true;
    }
    if (verbose) std::cout << "[build] building paperboat-scratchpad…" << std::endl;
    stage("compile");
    // --config: a multi-config generator (Visual Studio) would build Debug; single-config ones ignore it.
    auto res = ProcessRunner::run_sync({platform::cmake_command(engine_build), "--build", engine_build.string(),
                                        "--target", "paperboat-scratchpad", "--config", "Release"});
    if (!res.ok()) {
      if (error_msg) *error_msg = cmake_failure(res);
      return false;
    }
    if (elapsed_seconds) *elapsed_seconds = seconds_since(start_time);
    return true;
  }

  // an example's build is the user's, out of its folder: an example is read-only (paperboat#75)
  const fs::path build_dir = examples::build_dir(station_dir);
  std::error_code ec;
  if (build_dir.parent_path() != station_dir) fs::create_directories(build_dir.parent_path(), ec);

  if (clean) {
#ifdef _WIN32
    if (is_junction(build_dir)) {  // empty the short folder it points to; keep the link
      const fs::path target = fs::canonical(build_dir, ec);
      if (!ec) {
        fs::remove_all(target, ec);
        fs::create_directories(target, ec);
      }
    } else
#endif
      fs::remove_all(build_dir, ec);
  }
#ifdef _WIN32
  const fs::path cmake_dir = cmake_build_dir(station_dir, build_dir);
#else
  const fs::path& cmake_dir = build_dir;
#endif

  if (!needs_rebuild(station_dir, build_dir)) {
    if (verbose) std::cout << "[build] up to date (skipped)" << std::endl;
    if (elapsed_seconds) *elapsed_seconds = seconds_since(start_time);
    return true;
  }

  if (!fs::exists(build_dir / "CMakeCache.txt")) {
    if (verbose) std::cout << "[build] configuring with cmake…" << std::endl;
    stage("configure");
    std::vector<std::string> config_cmd = {platform::cmake_command(cmake_dir), "-S", station_dir.string(), "-B",
                                           cmake_dir.string()};
#ifndef _WIN32
    // Ninja when it is there, as the toolkit plugins build: faster, and a machine may have it and no make.
    if (ProcessRunner::run_sync({"ninja", "--version"}).ok()) config_cmd.push_back("-GNinja");
#endif
#ifdef _WIN32
    // Visual Studio puts a program under build/Release/; station.toml's `run` names build/<program>, as
    // on Linux. The per-configuration variable takes no configuration folder: the program lands there.
    config_cmd.push_back("-DCMAKE_RUNTIME_OUTPUT_DIRECTORY_RELEASE=" + cmake_dir.string());
#endif
    if (!root.empty() && fs::is_regular_file(root / "engine" / "CMakeLists.txt")) {
      config_cmd.push_back("-DPAPERBOAT_ENGINE_DIR=" + (root / "engine").string());
    } else if (const fs::path sdk = sdk_dir(); !sdk.empty()) {
      // An installed package: build against its SDK (pb#177), which is a Release build.
      config_cmd.push_back("-DPaperboat_DIR=" + sdk.string());
      config_cmd.push_back("-DCMAKE_BUILD_TYPE=Release");
    }
    auto config_res = ProcessRunner::run_sync(config_cmd);
    if (!config_res.ok()) {
      if (error_msg) *error_msg = "cmake configure failed: " + cmake_failure(config_res);
      return false;
    }
  }

  if (verbose) std::cout << "[build] compiling station…" << std::endl;
  stage("compile");
  auto build_res = ProcessRunner::run_sync(
      {platform::cmake_command(cmake_dir), "--build", cmake_dir.string(), "--config", "Release"});
  if (!build_res.ok()) {
    if (error_msg) *error_msg = "cmake build failed: " + cmake_failure(build_res);
    return false;
  }

  // Update stamp file
  {
    std::ofstream stamp(build_dir / ".paperboat-build.stamp");
    stamp << current_timestamp() << '\n';
  }

  if (elapsed_seconds) *elapsed_seconds = seconds_since(start_time);
  return true;
}

namespace {

#ifdef _WIN32
constexpr const char* kStationHost = "paperboat-station.exe";
constexpr const char* kPaperboat = "paperboat.exe";
#else
constexpr const char* kStationHost = "paperboat-station";
constexpr const char* kPaperboat = "paperboat";
#endif

// `name` in a folder of the PATH, or empty
fs::path on_path(const std::string& name) {
  const char* path = std::getenv("PATH");
  if (!path) return {};
  std::stringstream dirs(path);
  std::error_code ec;
  for (std::string dir; std::getline(dirs, dir, kPathSep);)
    if (!dir.empty() && fs::is_regular_file(fs::path(dir) / name, ec)) return fs::path(dir) / name;
  return {};
}

}  // namespace

fs::path StationManager::station_host() {
  if (const char* named = std::getenv("PAPERBOAT_STATION"); named && *named) return named;
  if (fs::path found = on_path(kStationHost); !found.empty()) return found;
  // beside the paperboat CLI: its packages put both in one bin/
  fs::path cli;
  if (const char* bin = std::getenv("PAPERBOAT_BIN"); bin && *bin)
    cli = fs::path(bin).has_parent_path() ? fs::path(bin) : on_path(bin);
  else cli = on_path(kPaperboat);
  std::error_code ec;
  if (!cli.empty() && fs::is_regular_file(cli.parent_path() / kStationHost, ec))
    return cli.parent_path() / kStationHost;
  return {};
}

// The FMU a station runs, named for a person ("fmu/<name>.fmu"), or empty: one in its fmu/ folder, or the one its
// sources load from PAPERBOAT_FMU_DIR (what Articula's export builds natively with)
std::string StationManager::fmu_of(const fs::path& dir) {
  std::error_code ec;
  if (fs::is_directory(dir / "fmu", ec))
    for (const auto& e : fs::directory_iterator(dir / "fmu", ec))
      if (e.path().extension() == ".fmu") return "fmu/" + e.path().filename().string();
  std::vector<fs::path> sources = {dir / "main.cpp"};
  if (fs::is_directory(dir / "domain", ec))
    for (const auto& e : fs::recursive_directory_iterator(dir / "domain", ec))
      if (e.is_regular_file(ec)) sources.push_back(e.path());
  for (const auto& f : sources) {
    std::ifstream in(f);
    const std::string text((std::istreambuf_iterator<char>(in)), {});
    if (text.find("PAPERBOAT_FMU_DIR") != std::string::npos) return "the one its sources load from PAPERBOAT_FMU_DIR";
  }
  return {};
}

std::string StationManager::fmu_refusal(const fs::path& dir, const fs::path& pst) {
  const auto fmu = fmu_of(dir);
  if (fmu.empty()) return {};
  std::string from = pst.empty() ? "<its .pst>" : pst.string();
  if (!pst.empty() && from.find_first_of(" \t'\"$`\\;&|()<>*?[]#~") != std::string::npos) {
    std::string quoted = "'";
    for (const char c : from) quoted += c == '\'' ? std::string("'\\''") : std::string(1, c);
    from = quoted + "'";
  }
  return "It runs an FMU (" + fmu +
         "), which Simplicial doesn't run: a station runs from its WebAssembly module, and an "
         "FMU is native code. Export it again on the equations path, with Articula 0.4.0 or newer: "
         "articula export --from-pst " +
         from;
}

fs::path StationManager::paperboat_cli() {
  fs::path cli;
  if (const char* bin = std::getenv("PAPERBOAT_BIN"); bin && *bin)
    cli = fs::path(bin).has_parent_path() ? fs::path(bin) : on_path(bin);
  else cli = on_path(kPaperboat);
  std::error_code ec;
  return !cli.empty() && fs::is_regular_file(cli, ec) ? cli : fs::path{};
}

std::string StationManager::paperboat_version() {
  const fs::path cli = paperboat_cli();
  if (cli.empty()) return {};
  const auto r = ProcessRunner::run_sync({cli.string(), "--version"}, {}, {}, std::chrono::seconds(20));
  if (!r.ok()) return {};
  // "paperboat 0.4.0" or "paperboat 0.5.0-dev": its last word
  std::string line = r.stdout_text.substr(0, r.stdout_text.find('\n'));
  while (!line.empty() && std::isspace(static_cast<unsigned char>(line.back()))) line.pop_back();
  const auto space = line.rfind(' ');
  return space == std::string::npos ? line : line.substr(space + 1);
}

bool StationManager::at_least(std::string_view version, std::string_view minimum) {
  // x.y.z against x.y.z: a pre-release (0.5.0-dev, a build of what becomes 0.5.0) counts as its release
  const auto numbers = [](std::string_view v) {
    std::array<long, 3> n{0, 0, 0};
    for (std::size_t i = 0; i < n.size() && !v.empty(); ++i) {
      std::size_t used = 0;
      while (used < v.size() && std::isdigit(static_cast<unsigned char>(v[used]))) ++used;
      if (used == 0) break;
      n[i] = std::stol(std::string(v.substr(0, used)));
      v.remove_prefix(used);
      if (v.empty() || v.front() != '.') break;
      v.remove_prefix(1);
    }
    return n;
  };
  return numbers(version) >= numbers(minimum);
}

StationManager::HostCommand StationManager::host_command(const fs::path& dir, const StationManifest& manifest,
                                                         bool build,
                                                         const std::function<void(std::string_view line)>& said) {
  HostCommand out;
  const fs::path host = station_host();
  if (host.empty()) {
    // a Paperboat older than this Simplicial's minimum has none (0.4.0): too old, not missing
    const std::string version = paperboat_version();
    if (!version.empty() && !at_least(version, kMinPaperboat)) {
      out.error = "Paperboat " + version +
                  " is too old for this Simplicial, which runs a C++ station in Paperboat's station host "
                  "(paperboat-station): install Paperboat " +
                  std::string(kMinPaperboat) + " or newer";
      return out;
    }
    out.error =
        "a C++ station runs in Paperboat's station host (paperboat-station), and it isn't installed: install Paperboat "
        "(or set PAPERBOAT_STATION to it)";
    return out;
  }
  // Its module, as pack finds it (scripts/package_station.py module): current, else built now
  const fs::path repo_root = toolkit::find_repo_root(dir);
  auto py_env = prepare_python_env(repo_root, dir);
  std::vector<std::string> args = {py_env.python_bin.string(), (repo_root / "scripts" / "package_station.py").string(),
                                   "module", "--dir", dir.string()};
  if (build) args.emplace_back("--build");
  // an example's (read-only) is built and kept in the cache, never in its folder (paperboat's QA of P8, B2)
  if (const fs::path kept = examples::module_dir(dir); kept != dir / "build-wasm")
    args.insert(args.end(), {"--out", kept.string()});
  const auto r = run_packer(args, repo_root, py_env.env, {}, [&](const std::string& line) {
    if (said) said(line);
  });
  try {
    const auto j = json::parse(r.stdout_text);
    if (!j.value("ok", false)) {
      out.error = j.value("error", "the station's module isn't there");
      return out;
    }
    out.built = j.value("built", false);
    out.command = {host.string(), "--module", j.at("module").get<std::string>(), "--descriptor",
                   (dir / (manifest.descriptor.empty() ? "descriptor.toml" : manifest.descriptor)).string()};
  } catch (const std::exception& e) {
    out.error =
        "can't find the station's module: " + (r.stderr_text.empty() ? std::string(e.what()) : headline(r.stderr_text));
  }
  return out;
}

std::string StationManager::native_reason(const fs::path& dir, const StationManifest& /*manifest*/) {
  fs::path root = toolkit::find_repo_root(dir);
  if (root.empty()) root = toolkit::find_repo_root();
  std::vector<std::string> needs;  // the optional toolkits it needs
  for (const auto& t : toolkit::list_toolkits(root, dir))
    if (t.required && !t.builtin) needs.push_back(t.name);
  if (needs.empty()) return {};
  const auto list = [](const std::vector<std::string>& names) {
    std::string out;
    for (const auto& n : names) out += (out.empty() ? "" : n == names.back() ? " and " : ", ") + n;
    return out + (names.size() > 1 ? " toolkits" : " toolkit");
  };
  const fs::path repo_root = toolkit::find_repo_root(dir);
  auto py_env = prepare_python_env(repo_root, dir);
  const auto r = run_packer({py_env.python_bin.string(), (repo_root / "scripts" / "package_station.py").string(),
                             "toolkits", "--dir", dir.string()},
                            repo_root, py_env.env, {}, {});
  try {
    const auto j = json::parse(r.stdout_text);
    if (!j.value("ok", false))
      return "It runs natively, not from its module: it needs the " + list(needs) +
             ", and Paperboat can't say whether its build "
             "image carries " +
             (needs.size() > 1 ? "them" : "it") + " (" + j.value("error", std::string("no answer")) + ")";
    if (j.contains("absent"))
      return "It runs natively, not from its module: it needs the " + list(needs) +
             ", and Paperboat isn't installed here (" + j.value("absent", std::string("paperboat")) +
             " can't be run): Paperboat's build image links " + (needs.size() > 1 ? "them" : "it") +
             " into the station's module";
    if (j.value("unknown", false))
      return "It runs natively, not from its module: it needs the " + list(needs) +
             ", and this Paperboat's build image links "
             "no toolkits (from the release after Paperboat 0.4.0)";
    const auto missing = j.value("missing", std::vector<std::string>{});
    if (!missing.empty())
      return "It runs natively, not from its module: it needs the " + list(missing) +
             ", which Paperboat's build image doesn't "
             "carry yet";
    return {};
  } catch (const std::exception&) {
    return "It runs natively, not from its module: it needs the " + list(needs) +
           ", and Paperboat can't say whether its build "
           "image carries " +
           (needs.size() > 1 ? "them" : "it");
  }
}

}  // namespace paperboat::core
