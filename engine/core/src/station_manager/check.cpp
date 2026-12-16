// StationManager, `check`: a station's manifest, catalog, a smoke run and its golden traces, stage by stage.

#include "common.hpp"

namespace paperboat::core {

using namespace station_manager_detail;

void StationManager::set_registry_extension(std::function<void(toolkit::Registry&)> extension) {
  registry_extension() = std::move(extension);
}

// Why the Python that smoke_test.py and golden.py run with isn't there, else empty. A check runs them on this computer
// (a container's Python can't reach the station's port on 127.0.0.1, paperboat#563), so with no python3 on the PATH, no
// virtualenv of the station's and no PAPERBOAT_PYTHON, it has nothing to run them with: say so, not a bare exit 127.
// On a Mac without the command line tools /usr/bin/python3 is still a file: Apple's stub, which opens a window that
// offers the tools when it runs. It is never run: `xcode-select -p` says whether the tools are there, and a Python that
// is that stub counts as missing when it fails.
StationManager::PythonSearch StationManager::PythonSearch::here() {
  PythonSearch search;
  if (const char* path = std::getenv("PATH")) search.path = path;
#ifdef __APPLE__
  search.apple_stub = "/usr/bin/python3";
#endif
  return search;
}

std::string StationManager::python_missing(const fs::path& python, const PythonSearch& where) {
  std::error_code ec;
  // a file that is Apple's stub, with no command line tools behind it, is not a Python
  const auto stub_without_tools = [&](const fs::path& found) {
    if (where.apple_stub.empty() || !fs::equivalent(found, where.apple_stub, ec)) return false;
    return !ProcessRunner::run_sync({where.xcode_select, "-p"}).ok();
  };
  if (python.has_parent_path()) {
    if (!fs::is_regular_file(python, ec))
      return "the Python named for the check (" + python.string() +
             ") isn't a file. Install Python 3, or set PAPERBOAT_PYTHON to one";
    if (stub_without_tools(python))
      return "the Python named for the check (" + python.string() +
             ") is Apple's stand-in, and the command line tools it stands for aren't installed. Run `xcode-select "
             "--install`, or set PAPERBOAT_PYTHON to another Python 3";
    return {};
  }
  std::stringstream dirs(where.path);
  for (std::string dir; std::getline(dirs, dir, kPathSep);) {
    if (dir.empty()) continue;
#ifdef _WIN32
    if (fs::is_regular_file(fs::path(dir) / (python.string() + ".exe"), ec)) return {};
#endif
    const fs::path found = fs::path(dir) / python;
    if (!fs::is_regular_file(found, ec)) continue;
    if (!stub_without_tools(found)) return {};
    // the first one on the PATH is the one that runs, and it is the stub
    return "no " + python.string() + " was found (" + where.apple_stub.string() +
           " here is Apple's stand-in: the command line tools it stands for aren't installed), and this station has no "
           "environment of its own (no .venv in its folder) to run the protocol tests in. `simplicial check` runs them "
           "with the Python on this computer: run `xcode-select --install`, or set PAPERBOAT_PYTHON to a Python 3";
  }
  return "no " + python.string() +
         " was found, and this station has no environment of its own (no .venv in its folder) to run the protocol "
         "tests in. `simplicial check` runs them with the Python on this computer: install Python 3, or set "
         "PAPERBOAT_PYTHON to one";
}

namespace {

// `check` in stages: the manifest and the folder, the catalog, a protocol smoke test on a live station, and the
// golden run. Each stage is a function over one StationCheck, and returns false when it failed, which ends the check.
struct StationCheck {
  CheckResult& res;
  const CheckProgress& progress;
  bool fast = false;
  fs::path dir;           // the station's folder (an archive's, unpacked)
  fs::path from_package;  // the archive checked, if one
  fs::path repo_root;
  toolkit::Registry registry;
  StationManifest manifest;
  fs::path descriptor;                          // dir / manifest.descriptor
  std::vector<std::string> required_toolkits;   // station.toml's, toolkit_requirements.toml's, the descriptor's
  std::vector<std::string> available_toolkits;  // what the descriptor may import: those, and every one with __all__
  StationManager::PythonEnv python;             // smoke_test.py's and golden.py's
  StationManager::HostCommand host;             // what the smoke test ran: golden runs the same
  int smoke_pid = 0, smoke_port = 0;            // the smoke test's station, stopped when the check ends

  StationCheck(CheckResult& result, const CheckProgress& on_progress) : res(result), progress(on_progress) {}
  StationCheck(const StationCheck&) = delete;
  StationCheck& operator=(const StationCheck&) = delete;
  ~StationCheck() {
    if (smoke_pid <= 0) return;
#ifdef _WIN32
    ProcessRunner::kill_pgid(smoke_pid, SIGTERM, 300);
#else
    kill(-smoke_pid, SIGTERM);
    kill(smoke_pid, SIGTERM);
#endif
    StationManager::free_port(smoke_port, 1000);
    StationManager::unregister_running_station(smoke_port);
  }

  // Each stage reports when it starts and when it ends (`simplicial check --json-stream`).
  void begin(const CheckStep& step) const {
    if (progress) progress(step, false);
  }
  void finish(const CheckStep& step) {
    res.steps.push_back(step);
    if (progress) progress(step, true);
  }
  // A stage that fails ends the check: it is the last step, its message the last error.
  bool fail(CheckStep& step, std::string message) {
    step.message = std::move(message);
    step.ok = false;
    res.errors.push_back(step.message);
    finish(step);
    return false;
  }
};

// Stage 1: the manifest, the files it names, the toolkits the station needs, and the descriptor's syntax.
bool check_manifest(StationCheck& c) {
  CheckResult& res = c.res;
  CheckStep step{"manifest", false, false, "", 0.0};
  c.begin(step);
  const auto t_start = std::chrono::steady_clock::now();

  std::string manifest_err;
  c.manifest = StationManager::load_manifest(c.dir, &manifest_err);
  const StationManifest& manifest = c.manifest;
  if (!manifest_err.empty() || !manifest.has_manifest) {
    return c.fail(step, manifest_err.empty() ? "failed to load station.toml" : manifest_err);
  }

  res.name = manifest.name;
  res.version = manifest.version;
  res.language = manifest.language;
  res.engine = manifest.engine;
  res.solver = manifest.solver;

  // A station that runs an FMU (Articula's FMU path) has no module, and no other way to run (articula#186)
  if (manifest.language == "cpp")
    if (const auto why = StationManager::fmu_refusal(c.dir, c.from_package); !why.empty()) return c.fail(step, why);

  c.descriptor = c.dir / manifest.descriptor;
  if (!fs::is_regular_file(c.descriptor)) {
    return c.fail(step, "descriptor file missing: " + manifest.descriptor);
  }

  // Dependencies: a Julia or Python station's packages are the user's, in every folder, in its runtime's user volume
  // (`paperboat package add <runtime> <package>`), not beside it.
  // Check build / entry point files
  if (manifest.language == "cpp") {
    if (!fs::is_regular_file(c.dir / "CMakeLists.txt")) {
      return c.fail(step, "CMakeLists.txt missing in C++ station: " + c.dir.string());
    }
  } else if (manifest.language == "python") {
    if (!fs::is_regular_file(c.dir / manifest.run) && !fs::is_regular_file(c.dir / "server.py")) {
      return c.fail(step, "Python entrypoint missing (" + manifest.run + " or server.py) in " + c.dir.string());
    }
  } else if (manifest.language == "julia") {
    if (!fs::is_regular_file(c.dir / manifest.run) && !fs::is_regular_file(c.dir / "server.jl")) {
      return c.fail(step, "Julia entrypoint missing (" + manifest.run + " or server.jl) in " + c.dir.string());
    }
  }

  // Check golden file if declared
  if (!manifest.golden.empty() && !fs::is_regular_file(c.dir / manifest.golden)) {
    return c.fail(step, "declared golden file missing: " + (c.dir / manifest.golden).string());
  }

  // Check required toolkits (load_toolkit_requirements: station.toml's, toolkit_requirements.toml's, the descriptor's).
  // A C++ station that runs from its module takes them from Paperboat's build image (paperboat#392), as its start does:
  // none need be installed here. Natively (native_reason, or no station host for a full check), they must be.
  const auto known = toolkit::list_toolkits(c.repo_root);
  for (const auto& r : toolkit::load_toolkit_requirements(c.dir, known)) add_unique(c.required_toolkits, r);
  const bool from_image =
      manifest.language == "cpp" && !c.required_toolkits.empty() && fs::is_regular_file(c.dir / "main.cpp") &&
      (c.fast || !StationManager::station_host().empty()) && StationManager::native_reason(c.dir, manifest).empty();
  for (const auto& tk : c.required_toolkits) {
    if (from_image) break;
    const fs::path tk_dir = toolkit::toolkit_dir(c.repo_root, tk);
    if (!fs::is_regular_file(tk_dir / "toolkit.toml")) {
      res.missing_toolkits.push_back(tk);
      res.warnings.push_back("missing required toolkit: " + tk);
    }
  }
  if (!res.missing_toolkits.empty()) {
    return c.fail(step, "missing required toolkit: " + res.missing_toolkits.front());
  }

  // Parse descriptor syntax
  bool has_all = std::find(manifest.toolkits.begin(), manifest.toolkits.end(), "__all__") != manifest.toolkits.end();
  try {
    auto doc = toml::parse_file(c.descriptor.string());
    res.domain = doc["domain"].value_or(manifest.name);
    for (const char* key : {"toolkits", "toolkit", "import"}) {
      if (auto arr = doc[key].as_array()) {
        for (const auto& el : *arr) {
          if (auto s = el.value<std::string>(); s && *s == "__all__") has_all = true;
        }
      } else if (auto s = doc[key].value<std::string>(); s && *s == "__all__") {
        has_all = true;
      }
    }
  } catch (const toml::parse_error& err) {
    return c.fail(step, "descriptor syntax error: " + c.descriptor.string() + ":" +
                            std::to_string(err.source().begin.line) + ":" + std::to_string(err.source().begin.column) +
                            ": " + std::string(err.description()));
  }

  // Available toolkits for descriptor loading (required toolkits + installed optional toolkits if __all__)
  c.available_toolkits = c.required_toolkits;
  if (has_all) {
    c.available_toolkits.push_back("__all__");
    for (const auto& k : known) {
      const fs::path tk_dir = toolkit::toolkit_dir(c.repo_root, k.name);
      if (fs::is_regular_file(tk_dir / "toolkit.toml")) add_unique(c.available_toolkits, k.name);
    }
  }

  step.duration_seconds = seconds_since(t_start);
  step.ok = true;
  step.message = "format 0, " + manifest.descriptor + ", " + manifest.language;
  if (!manifest.solver.empty()) {
    step.message += ", solver " + manifest.solver;
  }
  c.finish(step);
  res.manifest_ok = true;
  return true;
}

// The type a descriptor error names in quotes ("no block type \"x\""), or "".
std::string quoted_type(const std::string& msg) {
  const auto q1 = msg.find('"');
  if (q1 == std::string::npos) return {};
  const auto q2 = msg.find('"', q1 + 1);
  return q2 == std::string::npos ? std::string{} : msg.substr(q1 + 1, q2 - q1 - 1);
}

// Whether `type_name` is one of the domain's own blocks or station objects, which its code registers: named after the
// domain, or quoted in one of its sources.
bool is_domain_type(const fs::path& dir, const std::string& domain, const std::string& type_name) {
  if (type_name.empty()) return false;
  if (type_name == domain || type_name.starts_with(domain + "-") || type_name.starts_with(domain + "_")) return true;
  std::error_code ec;
  for (const auto& entry : fs::recursive_directory_iterator(dir, ec)) {
    if (entry.is_regular_file()) {
      auto ext = entry.path().extension().string();
      if (ext == ".cpp" || ext == ".hpp" || ext == ".h" || ext == ".py" || ext == ".jl") {
        std::ifstream ifs(entry.path());
        std::string content((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
        if (content.find("\"" + type_name + "\"") != std::string::npos ||
            content.find("'" + type_name + "'") != std::string::npos) {
          return true;
        }
      }
    }
  }
  return false;
}

// The domain's blocks and station objects are registered in C++ (or Python), which a static load cannot see: ask the
// built station what it offers. True when it answered with its counts.
bool count_from_station(StationCheck& c) {
  const StationManifest& manifest = c.manifest;
  const bool remote = manifest.language == "julia" || manifest.language == "python";
  // a C++ station's in the station host, from its module (paperboat#301); natively when it has a reason
  // (native_reason), or when no station host is installed (check is a developer's: it may build where run doesn't)
  StationManager::HostCommand host;
  if (!c.fast && manifest.language == "cpp") {
    if (!StationManager::station_host().empty() && StationManager::native_reason(c.dir, manifest).empty())
      host = StationManager::host_command(c.dir, manifest, true);
    else if (StationManager::ensure_built(c.dir, false, false, nullptr) && fs::is_regular_file(c.dir / manifest.run))
      host.command = {(c.dir / manifest.run).string()};
  }
  if (c.fast || (!remote && host.command.empty())) return false;
  std::vector<std::string> command = remote ? remote_command(c.dir) : host.command;
  command.emplace_back("--catalog");
  const auto probe = ProcessRunner::run_sync(command, c.dir);
  try {
    const auto got = nlohmann::json::parse(probe.stdout_text);
    c.res.block_count = static_cast<int>(got.at("blocks").size());
    c.res.object_count = static_cast<int>(got.at("objects").size());
    return probe.ok();
  } catch (const std::exception&) {
    return false;
  }
}

// Whether the station uses the built-in solvers: it names one, a block or station object of its catalog has a solver
// (an integrator, a lag, a `solver` parameter), or its code calls the solver API.
bool uses_solvers(const StationCheck& c) {
  if (!c.manifest.solver.empty()) return true;
  try {
    toolkit::DescriptorOptions desc_opts;
    desc_opts.optional_imports = c.available_toolkits;
    const auto cat = toolkit::load_descriptor_file(c.descriptor, c.registry, desc_opts);
    for (const auto& entry : cat.entries) {
      if (entry.def.type == "integrator" || entry.def.type == "lag") return true;
      for (const auto& p : entry.def.params)
        if (p.id == "solver") return true;
    }
    for (const auto& obj : cat.objects)
      for (const auto& p : obj.def.props)
        if (p.id == "solver") return true;
  } catch (...) {
  }
  std::error_code ec;
  for (const auto& entry : fs::recursive_directory_iterator(c.dir, ec)) {
    if (!entry.is_regular_file()) continue;
    const auto ext = entry.path().extension().string();
    if (ext != ".cpp" && ext != ".hpp" && ext != ".h" && ext != ".py" && ext != ".jl") continue;
    const auto pstr = entry.path().string();
    if (pstr.find("/build/") != std::string::npos || pstr.find("/.") != std::string::npos) continue;
    std::ifstream in(entry.path());
    std::string content((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    if (content.find("paperboat::solve") != std::string::npos || content.find("paperboat.solve") != std::string::npos ||
        content.find("paperboat::Model") != std::string::npos || content.find("paperboat.Model") != std::string::npos ||
        content.find("paperboat/toolkit/solve.hpp") != std::string::npos) {
      return true;
    }
  }
  return false;
}

// Stage 2: the catalog loads (its blocks and station objects counted), and the solver it uses starts.
bool check_catalog(StationCheck& c) {
  CheckResult& res = c.res;
  CheckStep step{"catalog", false, false, "", 0.0};
  c.begin(step);
  const auto t_start = std::chrono::steady_clock::now();

  bool catalog_success = false;
  try {
    toolkit::DescriptorOptions desc_opts;
    desc_opts.optional_imports = c.available_toolkits;
    const auto catalog = toolkit::load_descriptor_file(c.descriptor, c.registry, desc_opts);
    res.domain = catalog.domain.empty() ? res.domain : catalog.domain;
    res.block_count = static_cast<int>(catalog.entries.size());
    res.object_count = static_cast<int>(catalog.objects.size());
    res.has_starter_graph = !catalog.graph.empty();
    res.has_starter_station = !catalog.station.empty();
    catalog_success = true;
  } catch (const toolkit::DescriptorError& err) {
    std::string msg = err.what();
    if (msg.find("the catalog is empty") != std::string::npos && fs::is_directory(c.dir / "domain")) {
      res.warnings.push_back("domain defines its blocks in code: " + msg);
      catalog_success = true;
    } else if ((msg.find("no block type") != std::string::npos ||
                msg.find("no station template") != std::string::npos) &&
               is_domain_type(c.dir, res.domain, quoted_type(msg))) {
      if (!count_from_station(c))
        res.warnings.push_back("domain block/station template provided by runtime (counts need a built station): " +
                               msg);
      catalog_success = true;
    } else {
      step.message = msg;
      res.errors.push_back(msg);
    }
  } catch (const std::exception& err) {
    step.message = err.what();
    res.errors.push_back(err.what());
  }

  step.duration_seconds = seconds_since(t_start);

  if (!catalog_success) {
    step.ok = false;
    c.finish(step);
    return false;
  }

  if (uses_solvers(c)) {
    if (res.solver.empty()) {
      res.solver = "rk4";
    }
    try {
      auto s = toolkit::solve::make(res.solver);
    } catch (const std::exception& err) {
      return c.fail(step, "failed to initialize solver " + res.solver + ": " + err.what());
    }
  }

  step.ok = true;
  step.message = std::to_string(res.block_count) + " blocks, " + std::to_string(res.object_count) + " station objects";
  if (!res.solver.empty()) {
    step.message += ", solver " + res.solver;
  }
  c.finish(step);
  res.catalog_ok = true;
  return true;
}

// Stage 3: the station started (from its module in the station host, natively, or in a runtime) answers the protocol
// smoke test. It keeps running for the golden stage, and stops when the check ends.
bool check_smoke(StationCheck& c) {
  const StationManifest& manifest = c.manifest;
  CheckStep step{"smoke", false, false, "", 0.0};
  c.begin(step);
  const auto t_start = std::chrono::steady_clock::now();

  c.python = StationManager::prepare_python_env(c.repo_root, c.dir);
  if (const std::string why = StationManager::python_missing(c.python.python_bin); !why.empty())
    return c.fail(step, why);
  // a C++ station runs in the station host, from its module (paperboat#301); natively when it has a reason
  // (native_reason) or no station host is installed, as above
  if (manifest.language == "cpp" &&
      (StationManager::station_host().empty() || !StationManager::native_reason(c.dir, manifest).empty())) {
    std::string build_err;
    if (!StationManager::ensure_built(c.dir, false, false, &build_err))
      return c.fail(step, "build failed: " + build_err);
    const fs::path bin = c.dir / manifest.run;
    if (!fs::is_regular_file(bin)) return c.fail(step, "executable not found: " + bin.string());
    c.host.command = {bin.string()};
  } else if (manifest.language == "cpp") {
    c.host = StationManager::host_command(c.dir, manifest, true);
    if (!c.host.error.empty()) return c.fail(step, c.host.error);
  }

  const int smoke_port = StationManager::find_free_port(18765, 18999);
  if (smoke_port <= 0) {
    return c.fail(step, "no ephemeral port available for smoke test");
  }

  std::vector<std::string> launch_cmd = manifest.language == "cpp" ? c.host.command : remote_command(c.dir);
  launch_cmd.insert(launch_cmd.end(), {"--port", std::to_string(smoke_port)});

  fs::path log_path = StationManager::runtime_dir() / ("smoke-" + std::to_string(smoke_port) + ".log");
  made_runtime_dir();
  std::error_code ec;
  fs::remove(log_path, ec);  // an earlier check's, on the same port: a failure quotes this station's words only

  auto smoke_env = run_env(manifest, {});
  const int station_pid = ProcessRunner::run_detached(launch_cmd, c.dir, smoke_env, log_path);
  if (station_pid <= 0) {
    return c.fail(step, "failed to start station process");
  }
  c.smoke_pid = station_pid;
  c.smoke_port = smoke_port;

  RunningStation rb;
  rb.port = smoke_port;
  rb.pid = station_pid;
  rb.domain = c.res.domain;
  rb.station_dir = c.dir;
  rb.started_at = current_timestamp();
  StationManager::register_running_station(rb);

  bool listening = false;
  const int tries = manifest.language == "cpp" ? 50 : 1200;  // a runtime's first start may pull its image
  for (int i = 0; i < tries; ++i) {
    if (StationManager::is_port_listening(smoke_port)) {
      listening = true;
      break;
    }
    if (!ProcessRunner::is_alive(station_pid)) {
      break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
  }

  if (!listening) {
    std::string err_output;
    std::ifstream log_file(log_path);
    if (log_file) {
      std::stringstream buf;
      buf << log_file.rdbuf();
      err_output = buf.str();
    }
    return c.fail(step, "station failed to start on port " + std::to_string(smoke_port) +
                            (err_output.empty() ? "" : ": " + err_output));
  }

  fs::path smoke_script = c.repo_root / "protocol" / "smoke_test.py";
  auto smoke_res = ProcessRunner::run_sync(
      {c.python.python_bin.string(), smoke_script.string(), "--port", std::to_string(smoke_port)}, c.repo_root,
      c.python.env, std::chrono::milliseconds(20000));

  step.duration_seconds = seconds_since(t_start);

  if (!smoke_res.ok()) {
    std::string failure_msg = output_of(smoke_res);
    if (failure_msg.empty()) failure_msg = "smoke test failed (exit code " + std::to_string(smoke_res.exit_code) + ")";
    return c.fail(step, failure_msg);
  }

  step.ok = true;
  step.message = "protocol smoke test passed on port " + std::to_string(smoke_port);
  c.finish(step);
  c.res.smoke_ok = true;
  return true;
}

// Stage 4: the golden run (golden.py) ends as the station's expected.json says, when it declares one.
bool check_golden(StationCheck& c) {
  const StationManifest& manifest = c.manifest;
  CheckStep step{"golden", false, false, "", 0.0};
  c.begin(step);
  const auto t_start = std::chrono::steady_clock::now();

  if (manifest.golden.empty()) {
    step.skipped = true;
    step.ok = true;
    step.message = "no golden test declared";
    c.finish(step);
    c.res.golden_ok = true;
    return true;
  }

  if (const std::string why = StationManager::python_missing(c.python.python_bin); !why.empty())
    return c.fail(step, why);
  fs::path golden_script = c.repo_root / "protocol" / "golden.py";
  std::vector<std::string> golden_cmd = {c.python.python_bin.string(), golden_script.string(), c.dir.string()};
  // what the smoke test ran: a C++ station's module in the station host, or its native build
  if (manifest.language == "cpp")
    golden_cmd.insert(golden_cmd.end(), {"--command", nlohmann::json(c.host.command).dump()});
  auto golden_res = ProcessRunner::run_sync(golden_cmd, c.repo_root, c.python.env, std::chrono::milliseconds(30000));

  step.duration_seconds = seconds_since(t_start);

  if (!golden_res.ok()) {
    std::string failure_msg = output_of(golden_res);
    if (failure_msg.empty())
      failure_msg = "golden test failed (exit code " + std::to_string(golden_res.exit_code) + ")";
    return c.fail(step, failure_msg);
  }

  step.ok = true;
  step.message = manifest.golden + " matched";
  c.finish(step);
  c.res.golden_ok = true;
  return true;
}

}  // namespace

CheckResult StationManager::check_station(const fs::path& path, bool fast, const CheckProgress& progress) {
  CheckResult res;
  fs::path target = fix_pkk_typo(path.empty() ? fs::current_path() : path);
  const fs::path from_package = is_package(target) ? fs::absolute(target) : fs::path{};

  // If path is an archive (.pst or .paperboat-pkg or .pkk), unpack to a temporary directory for verification
  fs::path temp_unpack_dir;
  if (is_package(target)) {
    temp_unpack_dir = fs::temp_directory_path() / ("pb_check_" + target.stem().string());
    std::error_code ec;
    fs::remove_all(temp_unpack_dir, ec);
    auto u_res = unpack_station(target, temp_unpack_dir, /*verify=*/true);
    if (!u_res.ok) {
      // an FMU's refusal as it is (fmu_refusal), naming the package
      const bool fmu = u_res.errors.size() == 1 && u_res.errors.front().starts_with("It runs an FMU");
      res.errors.push_back(fmu ? u_res.errors.front() : "failed to unpack archive for verification");
      return res;
    }
    target = temp_unpack_dir;
  }

  struct TempCleaner {
    fs::path dir;
    ~TempCleaner() {
      if (!dir.empty()) {
        std::error_code ec;
        fs::remove_all(dir, ec);
      }
    }
  } temp_cleaner{temp_unpack_dir};

  const fs::path dir = resolve_station_dir(target);
  if (!fs::is_directory(dir)) {
    res.errors.push_back("station directory not found: " + path.string());
    return res;
  }

  // declared after temp_cleaner: the smoke test's station stops before the unpacked archive goes
  StationCheck check(res, progress);
  check.fast = fast;
  check.dir = dir;
  check.from_package = from_package;
  check.repo_root = toolkit::find_repo_root(dir);
  check.registry = toolkit::builtins();
  if (registry_extension()) registry_extension()(check.registry);

  if (!check_manifest(check) || !check_catalog(check)) return res;
  if (fast) {
    check.finish({"smoke", false, true, "skipped (--fast)", 0.0});
    check.finish({"golden", false, true, "skipped (--fast)", 0.0});
    res.ok = res.errors.empty();
    return res;
  }
  if (!check_smoke(check) || !check_golden(check)) return res;
  res.ok = res.errors.empty();
  return res;
}

}  // namespace paperboat::core
