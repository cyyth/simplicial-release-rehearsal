// StationManager, the web app: starting, stopping and building it.

#include "common.hpp"

namespace paperboat::core {

using namespace station_manager_detail;

bool StationManager::start_app(int port, const std::string& host, bool daemon, const fs::path& folder,
                               const fs::path& open) {
  const fs::path root = toolkit::find_repo_root();
  // An installed paperboat (.tar.gz, .zip) has no checkout to run `npm run dev`
  // in: it serves the web app built into share/paperboat/web itself.
  if (root.empty() || !fs::is_regular_file(root / "apps" / "web" / "package.json")) {
    const fs::path exe = platform::exe_path();
    fs::path web = root.empty() ? fs::path{} : root / "web" / "dist";  // the page, built (npm run build)
    if (!fs::is_regular_file(web / "index.html")) web = exe.parent_path().parent_path() / "share" / "paperboat" / "web";
    if (!fs::is_regular_file(web / "index.html")) {
      std::cerr
          << "error: no web app here: run it from a Paperboat checkout (npm install), or install a release package\n";
      return false;
    }
    if (!free_port(port, 2000)) {
      std::cerr << "error: port " << port << " is in use by another program: choose another with --port\n";
      return false;
    }
    if (daemon) {
      const fs::path log_path = platform::runtime_dir() / "paperboat-web.log";
      std::vector<std::string> argv = {exe.string(), "web", "start", "--port", std::to_string(port), "--host", host};
      if (!folder.empty()) argv.insert(argv.end(), {"--folder", folder.string()});
      if (!open.empty()) argv.insert(argv.end(), {"--open", open.string()});
      const int pid = ProcessRunner::run_detached(argv, web, {}, log_path);
      if (pid <= 0) return false;
      std::cout << "Web app on http://localhost:" << port << "/ in the background (PID " << pid << ", log: " << log_path
                << ")\n";
      return true;
    }
    return serve_files(web, port, host, folder, open) == 0;
  }

  if (!free_port(port, 2000)) {
    std::cerr << "error: port " << port << " is in use by another program: choose another with --port\n";
    return false;
  }

  std::cout << "==> Starting web application in dev mode on port " << port << "…\n";
  std::vector<std::string> args = {"npm", "run", "dev", "--", "--host", host, "--port", std::to_string(port)};

  if (daemon) {
    fs::path log_path = platform::runtime_dir() / "paperboat-web.log";
    int pid = ProcessRunner::run_detached(args, root, {}, log_path);
    if (pid > 0) {
      std::cout << "Web application started in background (PID " << pid << ", log: " << log_path << ")\n";
      return true;
    }
    return false;
  } else {
    return ProcessRunner::run_stream(args, root, {}, [](std::string_view stream, std::string_view line) {
             (stream == "stderr" ? std::cerr : std::cout) << line << std::endl;
           }) == 0;
  }
}

bool StationManager::stop_app(int port) {
  std::cout << "==> Stopping web application on port " << port << "…\n";
  if (!free_port(port, 2000)) {  // a unit of ours on it too; never another's paperboat-web.service
    std::cerr << "error: port " << port << " is held by another program, not Paperboat's web app: left alone\n";
    return false;
  }
  std::cout << "==> Web application stopped.\n";
  return true;
}

bool StationManager::restart_app(int port, const std::string& host) {
  stop_app(port);
  return start_app(port, host, false);
}

bool StationManager::build_app() {
  const fs::path root = toolkit::find_repo_root();
  if (root.empty()) {
    std::cerr << "error: repository root not found\n";
    return false;
  }

  std::cout << "==> Building web application…\n";
  auto res = ProcessRunner::run_sync({"npm", "run", "build"}, root);
  if (!res.ok()) {
    std::cerr << res.stderr_text << '\n';
    return false;
  }
  std::cout << res.stdout_text << '\n';
  std::cout << "==> Web build complete.\n";
  return true;
}

}  // namespace paperboat::core
