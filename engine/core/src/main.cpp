// A station's command line: serve the protocol, or run the starter once (`--run`) for a
// test that checks a station's result without a UI.

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <mutex>
#include <optional>
#include <random>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <io.h>
#else
#include <fcntl.h>
#include <unistd.h>
#endif

#include "paperboat/core/server.hpp"
#include "paperboat/core/record.hpp"
#include "paperboat/core/results.hpp"

#include <paperboat/toolkit/installer.hpp>
#include <paperboat/toolkit/platform.hpp>

namespace paperboat::core {
namespace {

// `--run`'s own stdout (#254): the protocol goes to a copy of descriptor 1 taken at start, and
// descriptor 1 is pointed at stderr while the station runs, so nothing its code or a library
// prints (an FMU's runtime writes its log to stdout) reaches the JSON lines.
class ProtocolOut final : std::streambuf {
 public:
  ProtocolOut() {
    std::cout.flush();
    std::fflush(stdout);
    // The copy is never inherited: a child the station starts (a helper left running) would hold the
    // run's stdout open, and a reader waiting for its end would wait for that child.
#if defined(_WIN32)
    const int copy = _dup(_fileno(stdout));
    if (copy >= 0) SetHandleInformation(reinterpret_cast<HANDLE>(_get_osfhandle(copy)), HANDLE_FLAG_INHERIT, 0);
    file_ = copy >= 0 ? _fdopen(copy, "wb") : nullptr;  // binary: the JSON lines end in \n, as on every platform
    if (file_ && _dup2(_fileno(stderr), _fileno(stdout)) != 0) close();
    // and the process's standard output handle, for code on another C runtime (an FMU built with MinGW) or WriteFile
    if (file_) SetStdHandle(STD_OUTPUT_HANDLE, GetStdHandle(STD_ERROR_HANDLE));
    if (file_) std::setvbuf(stdout, nullptr, _IONBF, 0);  // MSVC's _IOLBF is full buffering
#else
    const int copy = ::fcntl(STDOUT_FILENO, F_DUPFD_CLOEXEC, 3);
    file_ = copy >= 0 ? ::fdopen(copy, "w") : nullptr;
    if (file_ && ::dup2(STDERR_FILENO, STDOUT_FILENO) < 0) close();
    if (file_) std::setvbuf(stdout, nullptr, _IOLBF, BUFSIZ);  // what is printed reaches stderr line by line, in order
#endif
    if (!file_)
      std::cerr
          << "warning: --run could not set stdout apart: what the station prints goes into the protocol's lines\n";
  }
  ~ProtocolOut() override { close(); }
  ProtocolOut(const ProtocolOut&) = delete;
  ProtocolOut& operator=(const ProtocolOut&) = delete;
  // The stream to write the protocol to: std::cout when stdout couldn't be set apart.
  std::ostream& stream() { return file_ ? out_ : std::cout; }

 private:
  void close() {
    if (file_) std::fclose(file_);
    file_ = nullptr;
  }
  int_type overflow(int_type c) override {
    if (traits_type::eq_int_type(c, traits_type::eof())) return traits_type::not_eof(c);
    return std::fputc(traits_type::to_char_type(c), file_) == EOF ? traits_type::eof() : c;
  }
  std::streamsize xsputn(const char* s, std::streamsize n) override {
    return static_cast<std::streamsize>(std::fwrite(s, 1, static_cast<std::size_t>(n), file_));
  }
  int sync() override { return std::fflush(file_) == 0 ? 0 : -1; }

  std::FILE* file_ = nullptr;
  std::ostream out_{this};
};

// `--run`'s protocol stream, once (#302): taken as the process starts, before the station's main() and its
// static constructors print anything, when the command line asks for --run; else when paperboat::main runs it.
ProtocolOut& protocol_out() {
  static ProtocolOut out;
  return out;
}

std::mutex g_restart_mutex;
std::vector<std::string> g_restart_args;
std::function<void()> g_restart_handler;

}  // namespace

const std::string& server_id() {
  static const std::string id = [] {
    // a restart's: taken, and out of the environment, so nothing this process starts (a station, a build) has it
    if (const char* kept = std::getenv(kServerIdEnv); kept && *kept) {
      std::string was = kept;
#if defined(_WIN32)
      _putenv_s(kServerIdEnv, "");
#else
      unsetenv(kServerIdEnv);
#endif
      return was;
    }
    return fresh_server_id();
  }();
  return id;
}

std::string fresh_server_id() {
  std::random_device random;
  std::string made;
  static constexpr char kHex[] = "0123456789abcdef";
  for (int i = 0; i < 4; ++i)
    for (unsigned v = random(), b = 0; b < 8; ++b, v >>= 4) made += kHex[v & 15];
  return made;
}

void remember_args(int argc, char** argv) {
  std::vector<std::string> args;
  args.reserve(static_cast<std::size_t>(std::max(argc, 0)));
  for (int i = 0; i < argc; ++i) {
    if (argv[i]) args.emplace_back(argv[i]);
  }
  remember_args(std::move(args));
}

void remember_args(std::vector<std::string> args) {
  std::lock_guard lock(g_restart_mutex);
  g_restart_args = std::move(args);
}

namespace {
// An option of the command line this process remembers (remember_args, start_up): `--name value`'s value, or "".
std::string remembered_option(std::string_view name) {
  std::lock_guard lock(g_restart_mutex);
  for (std::size_t i = 1; i + 1 < g_restart_args.size(); ++i)
    if (g_restart_args[i] == name) return g_restart_args[i + 1];
  return {};
}
}  // namespace

std::filesystem::path station_module_path() {
  if (const std::string module = remembered_option("--module"); !module.empty())
    return std::filesystem::absolute(module).lexically_normal();
  return platform::exe_path();
}

void set_restart_handler(std::function<void()> on_restart) {
  std::lock_guard lock(g_restart_mutex);
  g_restart_handler = std::move(on_restart);
}

void exec_remembered_args() {
  std::vector<std::string> args;
  {
    std::lock_guard lock(g_restart_mutex);
    args = g_restart_args;
  }
  if (args.empty()) return;
  // the same server, started again: it keeps its id (server_id), so its pages carry on with it
#if defined(_WIN32)
  _putenv_s(kServerIdEnv, server_id().c_str());
#else
  setenv(kServerIdEnv, server_id().c_str(), 1);
#endif
#if defined(_WIN32)
  // The CLI keeps its station in a kill-on-close job: a process started here would die with the
  // CLI when it sees us exit. Ask it to start us again instead, so the rebuilt binary runs.
  if (const char* supervised = std::getenv(kSupervisedEnv); supervised && *supervised) std::exit(kRestartExit);
  // Otherwise start the same program again, detached, and end this one, so the binary that serves
  // the port next is the one just rebuilt (a toolkit install asks for this).
  std::string command;
  for (const auto& arg : args) {
    if (!command.empty()) command += ' ';
    command += '"';
    for (char c : arg) {
      if (c == '"') command += '\\';
      command += c;
    }
    command += '"';
  }
  STARTUPINFOA startup{};
  startup.cb = sizeof(startup);
  PROCESS_INFORMATION process{};
  if (CreateProcessA(nullptr, command.data(), nullptr, nullptr, FALSE, DETACHED_PROCESS, nullptr, nullptr, &startup,
                     &process)) {
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
  }
  std::exit(0);
#else
  std::vector<char*> argv;
  argv.reserve(args.size() + 1);
  for (auto& a : args) argv.push_back(a.data());
  argv.push_back(nullptr);
  execvp(argv[0], argv.data());
#endif
}

bool restart_process() {
  std::function<void()> handler;
  bool has_args = false;
  {
    std::lock_guard lock(g_restart_mutex);
    handler = g_restart_handler;
    has_args = !g_restart_args.empty();
  }
  if (handler) {
    handler();
    return true;
  }
  if (!has_args) return false;
  exec_remembered_args();
  return false;
}

Options parse_options(int argc, char** argv, int default_port) {
  Options options{.port = default_port, .run = false};
  for (int i = 1; i < argc; ++i) {
    const std::string arg = argv[i];
    if (arg == "--run") {
      options.run = true;
    } else if (arg == "--catalog") {
      options.catalog = true;
    } else if (arg == "--port" && i + 1 < argc) {
      options.port = std::stoi(argv[++i]);
    } else if (arg == "--var" && i + 1 < argc) {
      const std::string setting = argv[++i];
      const auto eq = setting.find('=');
      if (eq == std::string::npos || eq == 0) throw std::invalid_argument("--var takes name=value, not " + setting);
      options.vars.emplace_back(setting.substr(0, eq), setting.substr(eq + 1));
    } else if (arg == "--duration" && i + 1 < argc) {
      options.duration = std::stod(argv[++i]);
    } else if (arg == "--psf" && i + 1 < argc) {
      options.psf = argv[++i];
    } else {
      throw std::invalid_argument("unknown option " + arg +
                                  " (use --port N, --run, --catalog, --duration S, --psf P, --var name=value)");
    }
  }
  return options;
}

namespace {

// A station's own command line asking for --run: only the options parse_options reads (another program that links the
// SDK, the CLI's `run <dir> --run` say, has its own commands and is left alone), and never --catalog (it prints to stdout).
bool asks_run(int argc, char** argv) {
  if (argc <= 1 || !argv) return false;
  try {
    const Options options = parse_options(argc, argv, 0);
    return options.run && !options.catalog;
  } catch (const std::exception&) {
    return false;
  }
}

// Before every other static constructor in the station's program, as the C runtime hands them argv: ELF runs a
// constructor with a priority (101, the first one programs may take) ahead of every one without; Mach-O and the
// Windows CRT run them in link order. What a shared library prints as it loads still comes first (docs/stations.md).
#if defined(_WIN32)
const bool g_taken_early = [] {
  if (asks_run(__argc, __argv)) protocol_out();
  return true;
}();
#else
__attribute__((constructor(101))) void take_stdout_early(int argc, char** argv, char**) {
  if (asks_run(argc, argv)) protocol_out();
}
#endif

}  // namespace

std::string run_starter(const Station& station, std::ostream& out,
                        const std::vector<std::pair<std::string, std::string>>& vars, std::optional<double> duration) {
  return run_starter(*native_page(station), out, vars, duration);
}

std::string run_starter(Page& page, std::ostream& out, const std::vector<std::pair<std::string, std::string>>& vars,
                        std::optional<double> duration) {
  const PageInfo& info = page.info();
  if (!info.missing_imports.empty()) {
    std::string missing;
    for (const auto& m : info.missing_imports) missing += (missing.empty() ? "" : ", ") + m;
    out << json({{"type", "log"},
                 {"level", "error"},
                 {"text", "cannot run starter: missing required toolkits: " + missing}})
               .dump()
        << '\n';
    out << json({{"type", "run.finished"}, {"run", "run-1"}, {"status", "failed"}}).dump() << '\n';
    out.flush();
    return "failed";
  }
  // The flow file's starter (#253), with --var over its variables.
  FlowStart start = page.flow_start(info.initial_psf);
  json graph = std::move(start.graph);
  json station_objects = std::move(start.station);
  json variables = set_variables(std::move(start.variables), vars);
  // --duration, under the flow file's own run settings
  json settings = start.run.is_object() ? start.run : json::object();
  if (duration && !settings.contains("duration")) settings["duration"] = *duration;
  for (const auto& misfit : start.misfits)
    out << json({{"type", "log"}, {"level", "warn"}, {"text", "flow file: left out " + misfit}}).dump() << '\n';
  // A headless record (#277), when `paperboat run/open --record` asked for one: with what the flow file left out.
  std::optional<RunRecord> record;
  if (auto meta = record_meta_from_env()) {
    RunSettings run = info.run;
    run.real_time = false;
    json request = {{"graph", graph},
                    {"station", station_objects},
                    {"variables", variables},
                    {"settings", settings_json(with_overrides(run, settings))}};
    if (!start.misfits.empty()) request["left_out"] = start.misfits;
    record.emplace(std::move(*meta), info.engine, std::move(request));
  }
  // Its results (simplicial#465): spooled in the engine's cache, and zipped where --results asks (PAPERBOAT_RESULTS).
  std::unique_ptr<RunResults> results;
  const auto target = results_target_from_env();
  bool said = false;  // why they are not kept, said once: "no results written" would only say it again
  try {
    const std::string psf = remembered_option("--psf");
    ResultsStart given{.run = "run-1",
                       .engine = info.engine,
                       .station_dir = info.dir,
                       .flow = psf.empty() ? std::filesystem::path() : std::filesystem::absolute(psf),
                       .graph = graph,
                       .station = station_objects,
                       .variables = variables,
                       .module = station_module_path(),
                       .guaranteed = !info.rebuilds,  // a station's module, in Paperboat's station host
                       .target = target.value_or(std::filesystem::path())};
    try {
      RunSettings run = info.run;
      run.real_time = false;
      given.settings = settings_json(with_overrides(run, settings));
    } catch (...) {
      given.settings = settings;  // an invalid setting fails the run, which says so
    }
    if (target) {  // the toolkits it was made with: asked for only when a file is, a listing may wait on paperboat
      try {
        given.toolkit_root = toolkit::find_repo_root(info.dir);
        given.toolkits = json::parse(toolkit::toolkits_json(toolkit::list_toolkits(given.toolkit_root, info.dir)));
      } catch (...) {
        // the results are still worth keeping without them
      }
    }
    results = std::make_unique<RunResults>(std::move(given));
  } catch (const std::exception& err) {
    std::cerr << "error: this run's results are not kept: " << err.what() << '\n';
    said = true;
  }
  const auto emit = [&out, &record, &results](const json& msg) {
    if (record) {
      try {
        record->add(msg);
      } catch (const std::exception& err) {
        std::cerr << "error: cannot write run record: " << err.what() << '\n';
        record.reset();
      }
    }
    if (results) results->add(msg);
    out << msg.dump() << '\n';
  };
  const Records sink = results ? Records([sample = results->records(),
                                          as_messages = as_signal_messages(emit)](std::span<const Sample> samples) {
    sample(samples);
    as_messages(samples);
  })
                               : Records(nullptr);
  if (!page.initial_flow.empty()) graph["flow_dir"] = page.initial_flow.parent_path().generic_string();
  const LiveRun live{
      .paced = false,
      .report_source = results ? std::function<void(const RunDataSource&)>(
                                     [&results](const RunDataSource& source) { results->add_source(source); })
                               : nullptr};
  auto status = page.run("run-1", graph, station_objects, variables, settings, emit, sink, live, {});
  out.flush();  // a host may end the process right after (the Python bindings do)
  if (results && !results->error().empty()) {
    std::cerr << "error: this run's results are not kept: " << results->error() << '\n';
    said = true;
  }
  if (target && !(results && results->finished() && results->error().empty())) {
    if (!said) std::cerr << "error: no results written to " << target->string() << '\n';
    status = "failed";
  }
  return status;
}

namespace {

// What both main()s read before they start: the options, station.toml's [run] and the flow file. An exit code when
// they can't be read.
std::optional<int> start_up(int argc, char** argv, int default_port, Options& options, PageStart& start) {
  server_id();  // before anything is started: a restart's id leaves the environment
  {
    std::lock_guard lock(g_restart_mutex);
    if (g_restart_args.empty()) {  // a host (remote.cpp) may have remembered its own command line first
      for (int i = 0; i < argc; ++i)
        if (argv[i]) g_restart_args.emplace_back(argv[i]);
    }
  }
  try {
    options = parse_options(argc, argv, default_port);
  } catch (const std::exception& err) {
    std::cerr << err.what() << '\n';
    return 2;
  }
  if (const char* run = std::getenv("PAPERBOAT_RUN"); run && *run) {  // station.toml's [run], from paperboat
    try {
      start.run = json::parse(run);
      with_overrides(RunSettings{}, start.run);  // settings' shape, refused here as the station's own main refuses it
    } catch (const std::exception& err) {
      std::cerr << "error: PAPERBOAT_RUN (station.toml [run]): " << err.what() << '\n';
      return 2;
    }
  }
  if (!options.psf.empty()) {
    try {
      start.psf = load_json(options.psf);
      start.psf_name = std::filesystem::path(options.psf).stem().string();
      if (start.psf_name.ends_with(".paperboat")) start.psf_name = start.psf_name.substr(0, start.psf_name.size() - 10);
    } catch (const std::exception& err) {
      std::cerr << "error: cannot load flow file " << options.psf << ": " << err.what() << '\n';
      return 1;
    }
  }
  return std::nullopt;
}

// Both native pages and module hosts know the file's location. Keep it with the page,
// including interactive sessions, without changing the flow file sent to the editor.
std::unique_ptr<Page> started_page(std::unique_ptr<Page> page, const Options& options) {
  const auto& psf = page->info().initial_psf;
  if (!options.psf.empty() && psf.contains("flow") && psf["flow"].is_object())
    page->initial_flow = std::filesystem::absolute(options.psf);
  return page;
}

int run_or_say(Page& page, const Options& options) {
  try {
    return run_starter(page, protocol_out().stream(), options.vars, options.duration) == "done" ? 0 : 1;
  } catch (const std::invalid_argument& err) {
    std::cerr << err.what() << '\n';
    return 2;
  }
}

}  // namespace

int main(const PageMaker& pages, int argc, char** argv, int default_port) {
  Options options;
  PageStart start;
  if (const auto code = start_up(argc, argv, default_port, options, start)) return *code;
  std::unique_ptr<Page> first;
  try {
    first = started_page(pages(start), options);
  } catch (const std::exception& err) {
    std::cerr << "error: " << err.what() << '\n';
    return 1;
  }
  if (options.catalog) {  // the page's catalog message: its block and station object types
    const json catalog = first->hello().catalog;
    json blocks = json::array(), objects = json::array();
    for (const auto& b : catalog.value("blocks", json::array())) blocks.push_back(b.value("type", ""));
    for (const auto& o : catalog.value("objects", json::array())) objects.push_back(o.value("type", ""));
    std::cout << json{{"blocks", blocks}, {"objects", objects}}.dump() << '\n';
    return 0;
  }
  if (options.run) return run_or_say(*first, options);
  first.reset();
  return serve([&pages, start, options] { return started_page(pages(start), options); }, options.port);
}

int main(const Station& station, int argc, char** argv, int default_port) {
  Options options;
  PageStart start;
  if (const auto code = start_up(argc, argv, default_port, options, start)) return *code;
  Station b = station;
  if (!start.run.is_null()) {
    try {
      b.run = with_overrides(b.run, start.run);
    } catch (const std::exception& err) {
      std::cerr << "error: PAPERBOAT_RUN (station.toml [run]): " << err.what() << '\n';
      return 2;
    }
  }
  b.initial_psf = std::move(start.psf);
  b.initial_psf_name = std::move(start.psf_name);
  if (options.catalog) {
    // What the station really offers, with the blocks and station objects its code registered
    json blocks = json::array(), objects = json::array();
    for (const auto& e : b.catalog->entries) blocks.push_back(e.def.type);
    for (const auto& o : b.catalog->objects) objects.push_back(o.def.type);
    std::cout << json{{"blocks", blocks}, {"objects", objects}}.dump() << '\n';
    return 0;
  }
  const auto page = [&b, options] { return started_page(native_page(b), options); };
  if (options.run) return run_or_say(*page(), options);
  return serve(page, options.port);
}

}  // namespace paperboat::core
