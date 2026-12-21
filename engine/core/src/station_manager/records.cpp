// StationManager, the runtime records of running and starting stations, and `status --json`.

#include "common.hpp"

namespace paperboat::core {

using namespace station_manager_detail;

fs::path StationManager::runtime_dir() { return platform::runtime_dir(); }

// A record's text, when it is a regular file of this user's: opened without following a link and its
// owner checked on the open file, so nothing can be swapped in between. False: not ours, or unreadable.
static bool read_record(const fs::path& path, std::string& text) {
#ifdef _WIN32
  std::ifstream in(path, std::ios::binary);
  if (!in) return false;
  text.assign(std::istreambuf_iterator<char>(in), {});
  return true;
#else
  const int fd = ::open(path.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
  if (fd < 0) return false;
  struct stat st{};
  bool ok = ::fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_uid == getuid();
  text.clear();
  char buf[4096];
  for (ssize_t n; ok && (n = ::read(fd, buf, sizeof buf)) != 0;) {
    if (n < 0) ok = false;
    else text.append(buf, static_cast<std::size_t>(n));
  }
  ::close(fd);
  return ok;
#endif
}

// A record written whole, then renamed into place: a reader never sees half of it. The temp file is
// new (O_EXCL, never a link followed), 0600 from the start, and named for this process.
static void write_record(const fs::path& path, const std::string& text) {
  std::error_code ec;
  const fs::path tmp = path.string() + "." + std::to_string(platform::current_pid()) + ".tmp";
#ifdef _WIN32
  {
    std::ofstream out(tmp, std::ios::binary);
    if (!out) return;
    out << text;
  }
#else
  const int fd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
  if (fd < 0) return;
  bool ok = true;
  for (std::size_t at = 0; ok && at < text.size();) {
    const ssize_t n = ::write(fd, text.data() + at, text.size() - at);
    if (n <= 0) ok = false;
    else at += static_cast<std::size_t>(n);
  }
  if (::close(fd) != 0 || !ok) {
    fs::remove(tmp, ec);
    return;
  }
#endif
  fs::rename(tmp, path, ec);
  if (ec) fs::remove(tmp, ec);
}

// The runtime dir, made if missing: the user's alone (0700), as paperboatd makes it.
fs::path station_manager_detail::made_runtime_dir() {
  std::error_code ec;
  const fs::path dir = StationManager::runtime_dir();
  if (fs::create_directories(dir, ec)) fs::permissions(dir, fs::perms::owner_all, ec);
  return dir;
}

int station_manager_detail::recorded_pid(int port) {
  std::string text;
  if (read_record(StationManager::runtime_record_path(port), text)) {
    const json doc = json::parse(text, nullptr, false);
    const auto number = [&](const char* key) {
      return doc.is_object() && doc.contains(key) && doc[key].is_number_integer() ? doc[key].get<int>() : 0;
    };
    const int pid = number("pid");
    if (number("port") != port || pid <= 0 || !ProcessRunner::is_alive(pid)) return 0;
    // a record that knows when its process started: the PID must still be that process, not a reuse of it
    const long long started =
        doc.contains("pid_start") && doc["pid_start"].is_number_integer() ? doc["pid_start"].get<long long>() : 0;
    if (started == 0 || process_start(pid) == started) return pid;
  }
  return 0;
}

fs::path StationManager::runtime_record_path(int port) {
  return runtime_dir() / ("station-" + std::to_string(port) + ".json");
}

void StationManager::register_running_station(const RunningStation& station) {
  made_runtime_dir();
  const auto p = runtime_record_path(station.port);

  json doc = {{"port", station.port},
              {"pid", station.pid},
              {"engine", station.engine},
              {"domain", station.domain},
              {"cwd", station.cwd.string()},
              {"station_dir", station.station_dir.string()},
              {"executable", station.executable},
              {"ws_url", local_ws(station.ws_url) ? station.ws_url : ws_url(station.port)},
              {"started_at", station.started_at > 0 ? station.started_at : current_timestamp()}};
  if (station.page) doc["page"] = true;
  if (const long long started = process_start(station.pid)) doc["pid_start"] = started;

  write_record(p, doc.dump(2) + '\n');
}

void StationManager::unregister_running_station(int port) {
  std::error_code ec;
  const fs::path p = runtime_record_path(port);
  fs::remove(p, ec);
}

std::vector<RunningStation> StationManager::list_running_stations() {
  std::vector<RunningStation> result;
  std::vector<int> found_ports;
  if (const fs::path rdir = runtime_dir(); fs::is_directory(rdir)) {
    std::error_code ec;
    for (const auto& entry : fs::directory_iterator(rdir, ec)) {
      if (entry.is_symlink() || !entry.is_regular_file()) continue;  // a record is never a link
      const auto path = entry.path();
      if (!path.filename().string().starts_with("station-") || path.extension() != ".json") continue;
      std::string text;
      if (!read_record(path, text)) continue;  // not ours: neither read nor pruned

      try {
        auto doc = json::parse(text);
        int port = doc.value("port", 0);
        int pid = doc.value("pid", 0);
        if (doc.value("page", false)) {  // a page's server (serve_files): no station; its process prunes it
          if (pid <= 0 || !ProcessRunner::is_alive(pid)) {
            std::error_code rm_ec;
            fs::remove(path, rm_ec);
          }
          continue;
        }
        if (port <= 0 || pid <= 0 || !ProcessRunner::is_alive(pid) || !is_port_listening(port)) {
          // Prune stale file
          std::error_code rm_ec;
          fs::remove(path, rm_ec);
          continue;
        }

        RunningStation b;
        b.port = port;
        b.pid = pid;
        b.engine = doc.value("engine", "");
        b.domain = doc.value("domain", "");
        b.cwd = doc.value("cwd", "");
        b.station_dir = doc.value("station_dir", "");
        b.executable = doc.value("executable", "");
        b.ws_url = doc.value("ws_url", ws_url(port));
        if (!local_ws(b.ws_url)) continue;  // not on this machine: never connected to
        b.started_at = doc.value("started_at", int64_t{0});

        result.push_back(std::move(b));
        found_ports.push_back(port);
      } catch (...) {
        std::error_code rm_ec;
        fs::remove(path, rm_ec);
      }
    }
  }

  // A station started from a .pst: the start record of the process that started it names the archive and digest it
  // was unpacked from (its own record has the unpacked folder, one for every export of that name). A later start on a
  // port replaces an earlier one, and a failed start has no station.
  for (const auto& start : list_starting_stations()) {
    if (start.state == "failed" || start.package_path.empty() || start.package_sha256.empty()) continue;
    for (auto& b : result)
      if (b.port == start.port) {
        b.package_path = start.package_path;
        b.package_sha256 = start.package_sha256;
      }
  }

  // Fallback probe for the station ports: the examples (51301..51310), then the next free numbers. Only in the
  // user's own session: with a runtime dir of its own (a sandbox's, a test's) what listens there is someone else's (#301).
  const char* own_dir = std::getenv("PAPERBOAT_RUNTIME_DIR");
  const bool probe = !own_dir || !*own_dir;
  for (int p = 51301; probe && p <= 51335; ++p) {
    if (std::ranges::find(found_ports, p) != found_ports.end()) continue;
    if (is_port_listening(p)) {
      int pid = find_pid_by_port(p);
      if (pid > 0) {
        std::string cmd = ProcessRunner::read_cmdline(pid);
        RunningStation b;
        b.port = p;
        b.pid = pid;
        b.ws_url = ws_url(p);
        b.executable = cmd;

        // The first name found in the command line wins, so the order matters.
        static constexpr std::pair<std::string_view, std::string_view> known[] = {
            {"cart-pole", "paperboat/cart-pole-cpp"},
            {"parts", "paperboat/parts-cpp"},
            {"double-pendulum", "paperboat/double-pendulum-cpp"},
            {"mass-spring", "python"},
            {"runner", "python"},
            {"animation", "python"},
            {"chain", "python"},
            {"supply", "python"},
            {"parametric", "python"},
        };
        b.domain = "unknown";
        b.engine = "paperboat";
        for (const auto& [domain, engine] : known) {
          if (cmd.find(domain) != std::string::npos) {
            b.domain = domain;
            b.engine = engine;
            break;
          }
        }

        result.push_back(std::move(b));
      }
    }
  }

  std::ranges::sort(result, [](const RunningStation& a, const RunningStation& b) { return a.port < b.port; });
  return result;
}

namespace {
int64_t now_ms() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch())
      .count();
}
constexpr int64_t kFailedKeptMs = 60'000;  // a failed start stays this long for a wait screen to read

}  // namespace

fs::path StationManager::start_record_path(int pid) {
  return runtime_dir() / ("starting-" + std::to_string(pid) + ".json");
}

void StationManager::write_start_record(StartingStation& b) {
  std::error_code ec;
  made_runtime_dir();
  b.updated_at_ms = now_ms();
  if (b.started_at_ms ==
      0) {  // a new start: it replaces what earlier ones on its port left (a failure kept for its Install)
    b.started_at_ms = b.updated_at_ms;
    for (const auto& old : list_starting_stations())
      if (old.port == b.port && old.pid != b.pid) remove_start_record(old.pid);
  }
  json doc = {{"name", b.name},
              {"dir", b.dir.string()},
              {"port", b.port},
              {"pid", b.pid},
              {"state", b.state},
              {"stage", b.stage},
              {"started_at_ms", b.started_at_ms},
              {"updated_at_ms", b.updated_at_ms}};
  if (!b.error.empty()) doc["error"] = b.error;
  if (!b.missing.empty()) doc["missing"] = b.missing;
  if (!b.package_path.empty()) doc["package_path"] = b.package_path.string();
  if (!b.package_sha256.empty()) doc["package_sha256"] = b.package_sha256;
  // Written whole, then renamed into place: a reader never sees half a record.
  const fs::path path = start_record_path(b.pid);
  const fs::path tmp = path.string() + ".tmp";
  {
    std::ofstream out(tmp);
    if (!out) return;
    out << doc.dump() << '\n';
  }
  fs::rename(tmp, path, ec);
}

void StationManager::remove_start_record(int pid) {
  std::error_code ec;
  fs::remove(start_record_path(pid), ec);
}

std::vector<StartingStation> StationManager::list_starting_stations() {
  std::vector<StartingStation> out;
  const int64_t now = now_ms();
  {
    std::error_code ec;
    for (const auto& entry : fs::directory_iterator(runtime_dir(), ec)) {
      const auto path = entry.path();
      const std::string file = path.filename().string();
      if (!file.starts_with("starting-") || path.extension() != ".json" || entry.is_symlink()) continue;
      std::string text;
      if (!read_record(path, text)) continue;  // not ours: neither read nor pruned
      StartingStation b;
      try {
        const json doc = json::parse(text);
        b.name = doc.value("name", "");
        b.dir = doc.value("dir", "");
        b.port = doc.value("port", 0);
        b.pid = doc.value("pid", 0);
        b.state = doc.value("state", "");
        b.stage = doc.value("stage", "");
        b.started_at_ms = doc.value("started_at_ms", int64_t{0});
        b.updated_at_ms = doc.value("updated_at_ms", int64_t{0});
        b.error = doc.value("error", "");
        b.missing = doc.value("missing", std::vector<std::string>{});
        b.package_path = doc.value("package_path", "");
        b.package_sha256 = doc.value("package_sha256", "");
      } catch (...) {
        b.pid = 0;  // unreadable: pruned below
      }
      // A failed start is kept a minute (its process has usually exited); any other dies with its process.
      // One that failed for toolkits it needs stays until a later start on its port replaces it (write_start_record):
      // the wait screen offers to install them, and the install route reads them from it, however long that takes.
      const bool stale = b.state == "failed" ? b.missing.empty() && now - b.updated_at_ms > kFailedKeptMs
                                             : (b.pid <= 0 || !ProcessRunner::is_alive(b.pid));
      if (stale) {
        std::error_code rm;
        fs::remove(path, rm);
        continue;
      }
      out.push_back(std::move(b));
    }
  }
  std::ranges::sort(out, [](const StartingStation& a, const StartingStation& b) {
    return std::tie(a.started_at_ms, a.updated_at_ms) < std::tie(b.started_at_ms, b.updated_at_ms);
  });
  return out;
}

std::string StationManager::status_json(std::string_view filter) {
  const auto matches = [&](std::string_view name, int port) {
    return filter.empty() || filter == name || filter == std::to_string(port);
  };
  json list = json::array();
  const auto running = list_running_stations();
  const int64_t now = now_ms();
  const auto starting = list_starting_stations();  // oldest first
  for (std::size_t i = 0; i < starting.size(); ++i) {
    const auto& b = starting[i];
    // A later start on the same port replaces this one (a retry after a failure, say).
    if (std::any_of(starting.begin() + static_cast<std::ptrdiff_t>(i) + 1, starting.end(),
                    [&](const StartingStation& later) { return later.port == b.port; }))
      continue;
    // Once the station serves, it is running: its own record says so, below.
    if (b.state != "failed" && std::ranges::any_of(running, [&](const RunningStation& r) { return r.port == b.port; }))
      continue;
    if (!matches(b.name, b.port)) continue;
    json one = {{"name", b.name},
                {"state", b.state},
                {"stage", b.stage},
                {"port", b.port},
                {"pid", b.pid},
                {"dir", b.dir.string()},
                {"elapsed", std::round(static_cast<double>(now - b.started_at_ms) / 100.0) / 10.0}};
    if (!b.error.empty()) one["error"] = b.error;
    if (!b.missing.empty()) one["missing"] = b.missing;
    list.push_back(std::move(one));
  }
  const int64_t now_s = now / 1000;
  for (const auto& r : running) {
    const std::string name = r.domain.empty() ? r.engine : r.domain;
    // Asked for by the name its start used (its folder), or by its own.
    if (!matches(name, r.port) && !matches(r.station_dir.filename().string(), r.port)) continue;
    json one = {{"name", name},
                {"state", "running"},
                {"port", r.port},
                {"pid", r.pid},
                {"url", r.ws_url.empty() ? ws_url(r.port) : r.ws_url}};
    if (r.started_at > 0) one["elapsed"] = static_cast<double>(now_s - r.started_at);
    list.push_back(std::move(one));
  }
  return json{{"stations", list}}.dump();
}

}  // namespace paperboat::core
