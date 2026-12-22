#pragma once

// The server that speaks the protocol for a Station (run.hpp). A station's main() fills a
// Station and returns paperboat::core::main(station, argc, argv, port); see GUIDELINES §6.

#include <filesystem>
#include <functional>
#include <map>
#include <ostream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "paperboat/core/page.hpp"
#include "paperboat/core/run.hpp"

namespace paperboat::core {

// One connection's protocol state. Thread-safe: messages arrive on the socket's thread,
// runs execute on their own. `send` must be safe to call from any thread.
class Session {
 public:
  using Send = std::function<void(const std::string& text)>;
  // A live client's variables (variables.set with a source: Julix), for the server to share.
  using Remote = std::function<void(const json& variables, const std::string& source)>;
  // The live variables the server has now: a run and the station's show take them under the flow's own.
  using Live = std::function<json()>;
  Session(const Station& station, Send send, Remote remote = {}, Live live = {});  // sends the handshake
  // The same, asking `page` for what it computes (page.hpp): a station host's module, say.
  Session(std::unique_ptr<Page> page, Send send, Remote remote = {}, Live live = {});
  ~Session();
  Session(const Session&) = delete;
  Session& operator=(const Session&) = delete;

  void on_message(const std::string& text);
  /** Send a server message to this connection (the server's shared variables use it). */
  void send_message(const json& message);
  /** True on this session's own run or toolkit thread: a send there can be what closes the socket. */
  bool on_own_thread() const;
  /** A toolkit was installed, updated or removed anywhere (paperboat#258; `change` is toolkit_change's): the toolkits
   *  as they are now, with what changed, so the page offers a station restart. */
  void toolkits_changed(const json& change);
  /** The engine said something of itself (paperboat#663; `event` is engine_event's, as paperboatd sent it): the page
   *  says it once, in its toasts. */
  void engine_event(const json& event);
  /** The socket is gone: every later send is dropped. */
  void close();

 private:
  struct State;
  std::unique_ptr<State> state_;
};

json load_json(const std::filesystem::path& path);

// A station's command line: `--port N` (serve there) and `--run` (run the starter graph on
// the starter station once, headless and as fast as it can, print every protocol message
// as one JSON line, and exit: 0 when the run is done, 1 when it failed). `--var name=value`
// (any number of them) sets a default variable (#36) for that run.
struct Options {
  int port = 0;
  bool run = false;
  bool catalog = false;  // --catalog: print the catalog's block and station object types, then exit
  std::vector<std::pair<std::string, std::string>> vars = {};
  std::optional<double> duration = std::nullopt;
  std::string psf = "";
};
Options parse_options(int argc, char** argv, int default_port);  // throws std::invalid_argument

// The starter run of `--run`: every message to `out`, one JSON line each, with `vars` set
// over the descriptor's default variables. Returns the run's final status ("done",
// "failed"). Throws std::invalid_argument for a --var the station doesn't have, or a value
// that isn't of its type.
std::string run_starter(const Station& station, std::ostream& out,
                        const std::vector<std::pair<std::string, std::string>>& vars = {},
                        std::optional<double> duration = std::nullopt);
// The same for `page` (page.hpp): what a station host runs for a station's module. The flow file is the page's
// info().initial_psf.
std::string run_starter(Page& page, std::ostream& out,
                        const std::vector<std::pair<std::string, std::string>>& vars = {},
                        std::optional<double> duration = std::nullopt);

// with_vars, FlowStart and flow_start: page.hpp

// What a station's main() returns: parse the options, then serve or run the starter.
int main(const Station& station, int argc, char** argv, int default_port);

// What a page starts with, from the command line and the environment, as a station's main() reads them:
// station.toml's [run] (PAPERBOAT_RUN, null: none) and the flow file it was started with (--psf, null: none).
struct PageStart {
  json run = nullptr;
  json psf = nullptr;
  std::string psf_name = "";  // the flow file's name, without .paperboat.psf (psf.load's)
};
// One page per connection (and one for --run and --catalog), each from the same start. Throws what it can't start.
using PageMaker = std::function<std::unique_ptr<Page>(const PageStart&)>;
// The same main() for pages a station host makes (page.hpp): the same command line, PAPERBOAT_RUN, --run, --catalog
// (from the page's catalog) and restart, serving `pages`' pages.
int main(const PageMaker& pages, int argc, char** argv, int default_port);

// Who this server is (simplicial#395, the kit's ServerHello): a new id each time the process starts, the same after a
// restart (`station.restart` starts the same command again with it in kServerIdEnv). A station says it in its hello
// (`server`), and every HTTP answer carries it (kServerHeader); a request that names another id is refused (409), so a
// page whose server stopped never reaches the one that took its port (another session's, another Paperboat home's).
const std::string& server_id();
// A new id, as server_id makes one: a supervisor that starts a station again (Windows' kRestartExit) gives each of its
// starts the same one in kServerIdEnv, so a restart keeps it there too.
std::string fresh_server_id();
inline constexpr const char* kServerIdEnv = "PAPERBOAT_SERVER_ID";
inline constexpr const char* kServerHeader = "X-Paperboat-Server";

// The properties an older engine's protocol schema accepts, by the name of its definition: a message's `type` ("hello",
// "log", "toolkits.status"…), and "ToolkitStatus" for each entry of a message's `toolkits`. A station host reads them
// from the schema of the engine it serves for, so its messages pass that engine's smoke test (Simplicial 0.3.0 refuses
// the hello's `server`, a toolkit's `plugin` and a log's `msg`). Each message a Session sends after this leaves out every
// key its definition doesn't list; `type` always stays, and a definition not given (or given no keys) keeps them all.
// Given none, every message is sent whole, as before.
using SchemaKeys = std::map<std::string, std::vector<std::string>>;
void set_schema_keys(SchemaKeys keys);

// Remember the process command line so `station.restart` can relaunch the same command.
void remember_args(int argc, char** argv);
void remember_args(std::vector<std::string> args);
void set_restart_handler(std::function<void()> on_restart);
void exec_remembered_args();
bool restart_process();

// A station asked to restart while its launcher keeps it in a job (the CLI's kill-on-close job)
// ends with this code instead of spawning a replacement, which the job would kill: the launcher
// starts it again, so the rebuilt binary is the one that runs. Launchers set
// `PAPERBOAT_STATION_SUPERVISED=1` in the station's environment for that.
inline constexpr int kRestartExit = 75;
inline constexpr const char* kSupervisedEnv = "PAPERBOAT_STATION_SUPERVISED";

// Why a C++ station runs natively, not from its module in Paperboat's station host (StationManager::native_reason):
// an optional toolkit the build image doesn't carry, or its station.toml's `native`. The launcher sets it, the
// station says it in its hello (`native`), and the page's run notch shows it.
inline constexpr const char* kNativeEnv = "PAPERBOAT_STATION_NATIVE";

// `--port N` from the command line, or `fallback` (parse_options reads every option).
int port_arg(int argc, char** argv, int fallback);

// Serve the protocol on ws://127.0.0.1:port until the process ends. Returns non-zero if
// it can't listen.
int serve(const Station& station, int port);
// The same for pages made by `pages` (page.hpp): what a station host serves for a station's module.
int serve(std::function<std::unique_ptr<Page>()> pages, int port);

// Serves a built web app's folder (index.html, assets/) over HTTP until killed: an installed
// paperboat's `start` with no checkout (share/paperboat/web). Unknown paths get index.html, as a
// single-page app wants. `folder`, when given, is the workspace the page starts in (the folder, or the
// hub that holds it), as `paperboat app open simplicial <folder>` asks. `open`, a file in that folder or hub (a station
// package named on the command line): the first plain load of the page is sent to it (`/?open=`), so that window opens
// on that station's page. Returns 1 when the port can't be taken, or `open` is not a file there.
int serve_files(const std::filesystem::path& dir, int port, const std::string& host,
                const std::filesystem::path& folder = {}, const std::filesystem::path& open = {});

// The same server, started and stopped by the caller (a host such as the Python
// bindings, which must keep its own main loop for Ctrl+C).
class Server {
 public:
  // A page for each connection (page.hpp): native_page(station), or a station host's module.
  using Pages = std::function<std::unique_ptr<Page>()>;
  Server(const Station& station, int port);
  Server(Pages pages, int port);
  ~Server();
  Server(const Server&) = delete;
  Server& operator=(const Server&) = delete;
  std::string start();  // "" when listening, else why not
  const std::string& engine() const;
  void stop();

 private:
  struct State;
  std::unique_ptr<State> state_;
};

}  // namespace paperboat::core
