// What only this computer may ask (#136, #173, #174): a station's WebSocket refuses another site's page (its
// Origin), and the page server's routes refuse a name that isn't this computer's (DNS rebinding) and its share
// socket another site's page.

#include <chrono>
#include <csignal>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#include <catch2/catch_test_macros.hpp>
#include <ixwebsocket/IXNetSystem.h>
#include <ixwebsocket/IXWebSocket.h>
#include <nlohmann/json.hpp>
#include <paperboat/pbr/results.hpp>

#include "paperboat/core/process.hpp"
#include "paperboat/core/server.hpp"
#include "paperboat/core/write_failure.hpp"
#include "rig.hpp"

namespace core = paperboat::core;
namespace fs = std::filesystem;
using json = nlohmann::json;

namespace {

int test_port() { return 22000 + static_cast<int>(std::chrono::steady_clock::now().time_since_epoch().count() % 900); }

// The status line the server answers a GET of `path` with, asked as `host` ("" when nothing answers).
std::string status_of(int port, const std::string& path, const std::string& host) {
  const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  addr.sin_port = htons(static_cast<uint16_t>(port));
  addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  std::string out;
  if (::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof addr) == 0) {
    const std::string req = "GET " + path + " HTTP/1.1\r\nHost: " + host + "\r\nConnection: close\r\n\r\n";
    (void)::send(fd, req.data(), req.size(), 0);
    char buf[512];
    for (ssize_t n; (n = ::recv(fd, buf, sizeof buf, 0)) > 0;) out.append(buf, static_cast<std::size_t>(n));
  }
  ::close(fd);
  return out.substr(0, out.find("\r\n"));
}

// The whole answer (status line, headers, body) to `method path` from this computer's page (its own header).
std::string answer_of(int port, const std::string& method, const std::string& path, const std::string& body = "") {
  const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  addr.sin_port = htons(static_cast<uint16_t>(port));
  addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  std::string out;
  if (::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof addr) == 0) {
    const std::string req = method + " " + path + " HTTP/1.1\r\nHost: 127.0.0.1:" + std::to_string(port) +
                            "\r\nX-Paperboat-Page: 1\r\nContent-Length: " + std::to_string(body.size()) +
                            "\r\nConnection: close\r\n\r\n" + body;
    (void)::send(fd, req.data(), req.size(), 0);
    char buf[4096];
    for (ssize_t n; (n = ::recv(fd, buf, sizeof buf, 0)) > 0;) out.append(buf, static_cast<std::size_t>(n));
  }
  ::close(fd);
  return out;
}

// The whole answer to a GET of `path` with these `headers` (each "Name: value\r\n"), asked as this computer's own name.
std::string get_with(int port, const std::string& path, const std::string& headers) {
  const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  addr.sin_port = htons(static_cast<uint16_t>(port));
  addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  std::string out;
  if (::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof addr) == 0) {
    const std::string req = "GET " + path + " HTTP/1.1\r\nHost: 127.0.0.1:" + std::to_string(port) + "\r\n" + headers +
                            "Connection: close\r\n\r\n";
    (void)::send(fd, req.data(), req.size(), 0);
    char buf[4096];
    for (ssize_t n; (n = ::recv(fd, buf, sizeof buf, 0)) > 0;) out.append(buf, static_cast<std::size_t>(n));
  }
  ::close(fd);
  return out;
}

// What paperboat's `app open` does to wait for the server (start_session's listening()): connects to the port and
// closes it, asking nothing.
bool connects(int port) {
  const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  addr.sin_port = htons(static_cast<uint16_t>(port));
  addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  const bool ok = ::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof addr) == 0;
  ::close(fd);
  return ok;
}

// A WebSocket to `url` from `origin` ("": no Origin, a program), asking by the name `host` ("": the url's): whether
// the server answered it (a message came) and the code it closed with (0: still open).
struct Opened {
  bool answered = false;
  int closed = 0;
};
Opened open_from(const std::string& url, const std::string& origin, const std::string& host = "") {
  ix::WebSocket ws;
  ws.setUrl(url);
  ws.disableAutomaticReconnection();
  ix::WebSocketHttpHeaders headers;
  if (!origin.empty()) headers["Origin"] = origin;
  if (!host.empty()) headers["Host"] = host;
  ws.setExtraHeaders(headers);
  std::mutex mutex;
  Opened got;
  ws.setOnMessageCallback([&](const ix::WebSocketMessagePtr& m) {
    std::lock_guard lock(mutex);
    if (m->type == ix::WebSocketMessageType::Message) got.answered = true;
    if (m->type == ix::WebSocketMessageType::Close) got.closed = m->closeInfo.code;
  });
  ws.start();
  // an answer, or a close, within 10 s (a station under load builds its hello slowly); then a little longer, for a
  // close that follows an open
  for (int i = 0; i < 1000; ++i) {
    {
      std::lock_guard lock(mutex);
      if (got.answered || got.closed) break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  std::this_thread::sleep_for(std::chrono::milliseconds(200));
  Opened seen;
  {
    std::lock_guard lock(mutex);
    seen = got;
  }
  ws.stop();  // its own close comes in too: not the server's
  return seen;
}

}  // namespace

TEST_CASE("a station's WebSocket takes a page on this computer or a program, not another site's page") {
  ix::initNetSystem();
  static const core::Station station{.engine = "test", .catalog = &rig::catalog()};
  const int port = test_port();
  core::Server server(station, port);
  REQUIRE(server.start().empty());
  const std::string url = "ws://127.0.0.1:" + std::to_string(port);
  for (const std::string ok :
       {"", "http://127.0.0.1:30471", "http://localhost:51301", "http://[::1]:8080", "http://localhost"}) {
    INFO(ok);
    const auto got = open_from(url, ok);
    CHECK(got.answered);
    CHECK(got.closed == 0);
  }
  for (const std::string refused : {"https://evil.example", "http://localhost.evil.example",
                                    "http://127.0.0.1.evil.example:80", "null", "file://"}) {
    INFO(refused);
    const auto got = open_from(url, refused);
    CHECK_FALSE(got.answered);  // no hello, nor the open flow
    CHECK(got.closed == 4403);
  }
  // nor by another site's name that its DNS rebinds to 127.0.0.1 (the browser then sends that site's origin as its own)
  const auto rebound = open_from(url, "", "evil.example:" + std::to_string(port));
  CHECK_FALSE(rebound.answered);
  CHECK(rebound.closed == 4403);

  // its HTTP routes likewise: the live variables, its page's bridge
  const std::string here = "127.0.0.1:" + std::to_string(port);
  for (const std::string route : {"/variables.remote", "/paperboat/station.js"}) {
    INFO(route);
    CHECK(status_of(port, route, here) == "HTTP/1.1 200 OK");
    CHECK(status_of(port, route, "evil.example:" + std::to_string(port)).starts_with("HTTP/1.1 403"));
  }
}

#ifdef PAPERBOAT_TEST_CLI
TEST_CASE("the page server answers its routes only to this computer's name, and shares only with this computer") {
  ix::initNetSystem();
  // an app folder of its own: the page (any index.html), and the marks of an engine root
  const fs::path root = fs::temp_directory_path() / ("pb_local_only_" + std::to_string(::getpid()));
  fs::remove_all(root);
  fs::create_directories(root / "web" / "dist");
  fs::create_directories(root / "engine" / "toolkit");
  std::ofstream(root / "commands.toml") << "";
  std::ofstream(root / "web" / "dist" / "index.html") << "<!doctype html>";
  const int port = test_port();
  const int pid = core::ProcessRunner::run_detached(
      {PAPERBOAT_TEST_CLI, "web", "start", "--port", std::to_string(port), "--folder", root.string()}, root,
      {{"PAPERBOAT_ROOT", root.string()}, {"PAPERBOAT_NO_SCRATCHPAD", "1"}, {"PAPERBOAT_BIN", "false"}},
      root / "web.log");
  REQUIRE(pid > 0);
  const std::string here = "127.0.0.1:" + std::to_string(port);
  for (int i = 0; i < 100 && status_of(port, "/", here).empty(); ++i)
    std::this_thread::sleep_for(std::chrono::milliseconds(100));

  // every route: what each one answers this computer's names, and a 403 to another site's name that its DNS rebinds
  // to 127.0.0.1 (the browser takes the page server for that site's own, and lets the site read what it answers)
  const std::vector<std::string> routes = {"/",
                                           "/index.html",
                                           "/__paperboat/variables.remote",
                                           "/__paperboat/status",
                                           "/__paperboat/stations",
                                           "/__paperboat/toolkits",
                                           "/__paperboat/workspace",
                                           "/__paperboat/recent",
                                           "/__paperboat/settings",
                                           "/__paperboat/hubs",
                                           "/__paperboat/examples",
                                           "/__paperboat/station/log?port=1",
                                           "/__paperboat/station/find?name=x",
                                           "/__paperboat/hub/files?folder=" + root.string(),
                                           "/__paperboat/hub/apps",
                                           "/__paperboat/hub/sessions",
                                           "/__paperboat/package/check",
                                           "/__paperboat/package/install",
                                           "/__paperboat/package/make",
                                           "/__paperboat/package/pack",
                                           "/__paperboat/subsystems"};
  for (const auto& route : routes) {
    INFO(route);
    for (const std::string& ok : {here, "localhost:" + std::to_string(port), "[::1]:" + std::to_string(port)})
      CHECK_FALSE(status_of(port, route, ok).starts_with("HTTP/1.1 403"));
    for (const std::string& rebound :
         {"evil.example:" + std::to_string(port), std::string("localhost.evil.example"), std::string()})
      CHECK(status_of(port, route, rebound).starts_with("HTTP/1.1 403"));
  }

  const std::string share = "ws://" + here + "/__paperboat/share";
  CHECK(open_from(share, "").closed == 0);  // Julix
  CHECK(open_from(share, "https://evil.example").closed == 4403);
  CHECK(open_from(share, "", "evil.example:" + std::to_string(port)).closed == 4403);

  core::ProcessRunner::kill_pid(pid);
  fs::remove_all(root);
}

// `simplicial <path>.pst` (web start --open): the first load of the page by a browser is sent to the package's page, once.
// What the server is asked before that is not the window: paperboat's `app open` waits by connecting to the port, a
// script by a GET of `/` that says no Accept or `*/*`, and none of them spends the one redirect.
TEST_CASE(
    "a package named on the command line takes the first page load of a browser, whatever probed the server first") {
  ix::initNetSystem();
  const fs::path root = fs::temp_directory_path() / ("pb_launch_" + std::to_string(::getpid()));
  fs::remove_all(root);
  fs::create_directories(root / "web" / "dist");
  fs::create_directories(root / "engine" / "toolkit");
  fs::create_directories(root / "stations");
  std::ofstream(root / "commands.toml") << "";
  std::ofstream(root / "web" / "dist" / "index.html") << "<!doctype html>";
  std::ofstream(root / "stations" / "x y.pst") << "a package";
  const int port = test_port();
  const int pid = core::ProcessRunner::run_detached(
      {PAPERBOAT_TEST_CLI, "web", "start", "--port", std::to_string(port), "--folder", root.string(), "--open",
       (root / "stations" / "x y.pst").string()},
      root, {{"PAPERBOAT_ROOT", root.string()}, {"PAPERBOAT_NO_SCRATCHPAD", "1"}, {"PAPERBOAT_BIN", "false"}},
      root / "web.log");
  REQUIRE(pid > 0);
  for (int i = 0; i < 100 && !connects(port); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(100));
  REQUIRE(connects(port));

  const std::string browser = "Accept: text/html,application/xhtml+xml,application/xml;q=0.9,*/*;q=0.8\r\n";
  // the probes first: a connect that asks nothing, a GET with no Accept (curl, a readiness loop), `*/*` (fetch), JSON
  const std::string plain = get_with(port, "/", "");
  CHECK(plain.starts_with("HTTP/1.1 200"));
  CHECK(get_with(port, "/", "Accept: */*\r\n").starts_with("HTTP/1.1 200"));
  CHECK(get_with(port, "/", "Accept: application/json\r\n").starts_with("HTTP/1.1 200"));
  CHECK(get_with(port, "/__paperboat/workspace", "X-Paperboat-Page: 1\r\n" + browser).starts_with("HTTP/1.1 200"));
  CHECK(get_with(port, "/?a=1", browser).starts_with("HTTP/1.1 200"));  // not the plain address
  // then the window's load: sent to the package, as the address a window on a file has (its path in the folder)
  const std::string first = get_with(port, "/", browser);
  CHECK(first.starts_with("HTTP/1.1 302"));
  CHECK(first.find("Location: /?open=%3Astations/x%20y.pst\r\n") != std::string::npos);
  // once: a window opened or reloaded later is the page's own
  CHECK(get_with(port, "/", browser).starts_with("HTTP/1.1 200"));

  core::ProcessRunner::kill_pid(pid);
  fs::remove_all(root);
}

// The hub's other apps (paperboat-ui#129, simplicial#223): the installed apps and what runs, as the CLI lists them,
// and another app's page at a file of the hub tree (`app open <app> <root> --no-open`, `?open=` the file's path).
TEST_CASE("the page server lists the CLI's apps and sessions, and opens a file of the folder in another app") {
  ix::initNetSystem();
  const fs::path root = fs::temp_directory_path() / ("pb_hub_apps_" + std::to_string(::getpid()));
  fs::remove_all(root);
  fs::create_directories(root / "web" / "dist");
  fs::create_directories(root / "engine" / "toolkit");
  fs::create_directories(root / "ws" / "notes");
  std::ofstream(root / "commands.toml") << "";
  std::ofstream(root / "web" / "dist" / "index.html") << "<!doctype html>";
  std::ofstream(root / "ws" / "notes" / "step 1.md") << "# Step\n";
  const fs::path cli = root / "paperboat", said = root / "said";
  std::ofstream(cli)
      << "#!/bin/sh\necho \"$*\" >> " << said.string() << "\ncase \"$1 $2\" in\n"
      << "  \"app list\") echo '[{\"name\":\"malachite\",\"label\":\"Malachite\",\"opens\":[\"md\"],\"installed\":{}}]' ;;\n"
      << "  \"session list\") echo '[{\"id\":\"malachite-1\",\"app\":\"malachite\",\"url\":\"http://127.0.0.1:30474/\",\"project\":\"/w\"}]' ;;\n"
      << "  \"app open\") echo '{\"url\":\"http://127.0.0.1:30474\"}' ;;\n  *) exit 1 ;;\nesac\n";
  fs::permissions(cli, fs::perms::owner_all);
  const int port = test_port();
  const int pid = core::ProcessRunner::run_detached(
      {PAPERBOAT_TEST_CLI, "web", "start", "--port", std::to_string(port), "--folder", root.string()}, root,
      {{"PAPERBOAT_ROOT", root.string()}, {"PAPERBOAT_NO_SCRATCHPAD", "1"}, {"PAPERBOAT_BIN", cli.string()}},
      root / "web.log");
  REQUIRE(pid > 0);
  for (int i = 0; i < 100 && status_of(port, "/", "127.0.0.1:" + std::to_string(port)).empty(); ++i)
    std::this_thread::sleep_for(std::chrono::milliseconds(100));

  CHECK(answer_of(port, "GET", "/__paperboat/hub/apps").find(R"("name":"malachite")") != std::string::npos);
  CHECK(answer_of(port, "GET", "/__paperboat/hub/sessions").find(R"("project":"/w")") != std::string::npos);
  const std::string folder = "folder=" + (root / "ws").string();
  const std::string opened =
      answer_of(port, "POST", "/__paperboat/hub/open?" + folder + "&path=notes%2Fstep%201.md&app=malachite");
  CHECK(opened.starts_with("HTTP/1.1 200"));
  CHECK(opened.find(R"({"url":"http://127.0.0.1:30474/?open=notes/step%201.md"})") != std::string::npos);
  // a GET, a name that isn't an app's, a file outside the folder or not there: refused, and the CLI never asked
  CHECK(answer_of(port, "GET", "/__paperboat/hub/open?" + folder + "&path=notes%2Fstep%201.md&app=malachite")
            .starts_with("HTTP/1.1 405"));
  CHECK(answer_of(port, "POST", "/__paperboat/hub/open?" + folder + "&path=notes%2Fstep%201.md&app=..%2Fx")
            .starts_with("HTTP/1.1 400"));
  CHECK(answer_of(port, "POST", "/__paperboat/hub/open?" + folder + "&path=..%2Fcommands.toml&app=malachite")
            .starts_with("HTTP/1.1 400"));
  const std::string gone = answer_of(port, "POST", "/__paperboat/hub/open?" + folder + "&path=gone.md&app=malachite");
  CHECK(gone.starts_with("HTTP/1.1 400"));
  // the refusal's id in the catalogue (web/src/messages.ts) beside its words: the page's toast links its docs
  CHECK(gone.find("X-Paperboat-Msg: simplicial.msg.request") != std::string::npos);
  CHECK(gone.find("an app and a file in the hub or folder") != std::string::npos);
  // Open in Malachite: its page on the folder for the page to go to (a morph, or a window as the setting says), never a
  // window the CLI opens (QA of Morph mode, B3)
  const auto malachite = answer_of(port, "POST", "/__paperboat/hub/malachite?" + folder);
  CHECK(malachite.starts_with("HTTP/1.1 200"));
  CHECK(malachite.find(R"({"url":"http://127.0.0.1:30474/"})") != std::string::npos);
  CHECK(answer_of(port, "GET", "/__paperboat/hub/malachite?" + folder).starts_with("HTTP/1.1 405"));
  std::ifstream in(said);
  std::string line;
  int opens = 0, windows = 0;
  while (std::getline(in, line)) {
    opens += line.starts_with("app open malachite " + (root / "ws").string() + " --no-open");
    windows += line == "app open malachite " + (root / "ws").string();
  }
  CHECK(opens == 2);
  CHECK(windows == 0);

  core::ProcessRunner::kill_pid(pid);
  fs::remove_all(root);
}

// What a .pss needs (paperboat#259, #282): the page asks the CLI (`package check --needs`, the one version rule) and
// installs what it offers (`package install <package>@<version>`); a refusal is the CLI's words; only from the page.
// The install goes on in the background, as a station's start does: answered at once with its id, its latest line
// and its end read from GET ?id= (a request never waits on a build that can take minutes).
TEST_CASE("the page server checks a file's needs with the CLI and installs what it offers, in the background") {
  ix::initNetSystem();
  const fs::path root = fs::temp_directory_path() / ("pb_needs_" + std::to_string(::getpid()));
  fs::remove_all(root);
  fs::create_directories(root / "web" / "dist");
  fs::create_directories(root / "engine" / "toolkit");
  std::ofstream(root / "commands.toml") << "";
  std::ofstream(root / "web" / "dist" / "index.html") << "<!doctype html>";
  const fs::path cli = root / "paperboat", said = root / "said";
  std::ofstream(cli)
      << "#!/bin/sh\nprintf '%s\\n' \"$*\" >> " << said.string() << "\ncase \"$1 $2 $3\" in\n"
      << "  \"package check --needs\") echo '[{\"kind\":\"toolkit\",\"name\":\"control\",\"range\":\"^0.3.1\",\"state\":\"missing\",\"have\":null,"
      << "\"from\":null,\"install\":{\"package\":\"control\",\"version\":\"0.3.1\",\"update\":false}}]' ;;\n"
      << "  \"package install control@0.3.1\") echo 'building control 0.3.1'; sleep 1; exit 0 ;;\n"
      << "  \"package install mpc@0.2.0\") echo 'mpc can'\"'\"'t be installed: ControlSystems 1.10 needs Polynomials 4' >&2; exit 1 ;;\n"
      << "  *) exit 1 ;;\nesac\n";
  fs::permissions(cli, fs::perms::owner_all);
  const int port = test_port();
  const int pid = core::ProcessRunner::run_detached(
      {PAPERBOAT_TEST_CLI, "web", "start", "--port", std::to_string(port), "--folder", root.string()}, root,
      {{"PAPERBOAT_ROOT", root.string()}, {"PAPERBOAT_NO_SCRATCHPAD", "1"}, {"PAPERBOAT_BIN", cli.string()}},
      root / "web.log");
  REQUIRE(pid > 0);
  for (int i = 0; i < 100 && status_of(port, "/", "127.0.0.1:" + std::to_string(port)).empty(); ++i)
    std::this_thread::sleep_for(std::chrono::milliseconds(100));

  const std::string needs = R"([{"kind":"toolkit","name":"control","range":"^0.3.1"}])";
  const std::string checked = answer_of(port, "POST", "/__paperboat/package/check", needs);
  CHECK(checked.starts_with("HTTP/1.1 200"));
  CHECK(checked.find(R"("install":{"package":"control","update":false,"version":"0.3.1"})") != std::string::npos);
  CHECK(answer_of(port, "POST", "/__paperboat/package/check", "control").starts_with("HTTP/1.1 400"));
  // an install's state: {state: working|done|failed, line, error}, polled until it ends (10 s at most here)
  const auto id_of = [](const std::string& answer) {
    const json j = json::parse(answer.substr(answer.find("\r\n\r\n") + 4), nullptr, false);
    return j.is_object() && j.contains("id") ? std::to_string(j["id"].get<int>()) : std::string();
  };
  const auto state_of = [&](const std::string& id) {
    const std::string a = answer_of(port, "GET", "/__paperboat/package/install?id=" + id);
    return json::parse(a.substr(a.find("\r\n\r\n") + 4), nullptr, false);
  };
  const auto ended = [&](const std::string& id) {
    json s;
    for (int i = 0; i < 100; ++i, std::this_thread::sleep_for(std::chrono::milliseconds(100)))
      if (s = state_of(id); s.is_object() && s.value("state", "") != "working") break;
    return s;
  };
  const std::string started = answer_of(port, "POST", "/__paperboat/package/install?package=control&version=0.3.1");
  CHECK(started.starts_with("HTTP/1.1 202"));  // at once, while the CLI still works
  const std::string id = id_of(started);
  REQUIRE_FALSE(id.empty());
  json seen;
  for (int i = 0; i < 50; ++i, std::this_thread::sleep_for(std::chrono::milliseconds(20)))
    if (seen = state_of(id); seen.value("line", "") != "") break;
  CHECK(seen.value("state", "") == "working");
  CHECK(seen.value("line", "") == "building control 0.3.1");
  // the same install asked again while it runs is the same one, not a second CLI
  CHECK(id_of(answer_of(port, "POST", "/__paperboat/package/install?package=control&version=0.3.1")) == id);
  CHECK(ended(id).value("state", "") == "done");
  const std::string refusing = id_of(answer_of(port, "POST", "/__paperboat/package/install?package=mpc&version=0.2.0"));
  REQUIRE_FALSE(refusing.empty());
  const json refused = ended(refusing);
  CHECK(refused.value("state", "") == "failed");
  CHECK(refused.value("error", "").find("ControlSystems 1.10 needs Polynomials 4") != std::string::npos);
  CHECK(answer_of(port, "GET", "/__paperboat/package/install?id=99999").starts_with("HTTP/1.1 404"));
  CHECK(answer_of(port, "GET", "/__paperboat/package/install?id=x").starts_with("HTTP/1.1 400"));
  // a GET that would install, or words that would be an option or a path: refused, and the CLI never asked
  CHECK(
      answer_of(port, "GET", "/__paperboat/package/install?package=control&version=0.3.1").starts_with("HTTP/1.1 400"));
  CHECK(
      answer_of(port, "POST", "/__paperboat/package/install?package=--from&version=0.3.1").starts_with("HTTP/1.1 400"));
  CHECK(answer_of(port, "POST", "/__paperboat/package/install?package=control&version=..%2Fx")
            .starts_with("HTTP/1.1 400"));
  std::ifstream in(said);
  std::vector<std::string> lines;
  for (std::string line; std::getline(in, line);)
    if (line.starts_with("package ")) lines.push_back(line);  // the server asks other things as it starts (hub list, …)
  CHECK(lines == std::vector<std::string>{"package check --needs " + needs + " --json", "package install control@0.3.1",
                                          "package install mpc@0.2.0"});

  core::ProcessRunner::kill_pid(pid);
  fs::remove_all(root);
}

// A background install never takes the page server's signals (#282): the server stopped (SIGTERM) while
// `package install` runs stops that install, by its pid, and then goes as it always did. It used to hand its SIGTERM
// to the install and keep running, the install's CLI going on without it.
TEST_CASE("the page server stopped during an install stops the install and goes") {
  ix::initNetSystem();
  const fs::path root = fs::temp_directory_path() / ("pb_install_stop_" + std::to_string(::getpid()));
  fs::remove_all(root);
  fs::create_directories(root / "web" / "dist");
  fs::create_directories(root / "engine" / "toolkit");
  std::ofstream(root / "commands.toml") << "";
  std::ofstream(root / "web" / "dist" / "index.html") << "<!doctype html>";
  const fs::path cli = root / "paperboat", child = root / "child";
  // its install says its pid and holds (a build), until it is stopped or a minute goes by
  std::ofstream(cli)
      << "#!/bin/sh\ncase \"$1 $2\" in\n"
      << "  \"package install\") echo $$ > " << child.string()
      << "; echo 'building control 0.3.1'; i=0; while [ $i -lt 600 ]; do sleep 0.1; i=$((i+1)); done; exit 0 ;;\n"
      << "  *) exit 1 ;;\nesac\n";
  fs::permissions(cli, fs::perms::owner_all);
  const int port = test_port();
  const int pid = core::ProcessRunner::run_detached(
      {PAPERBOAT_TEST_CLI, "web", "start", "--port", std::to_string(port), "--folder", root.string()}, root,
      {{"PAPERBOAT_ROOT", root.string()}, {"PAPERBOAT_NO_SCRATCHPAD", "1"}, {"PAPERBOAT_BIN", cli.string()}},
      root / "web.log");
  REQUIRE(pid > 0);
  for (int i = 0; i < 100 && status_of(port, "/", "127.0.0.1:" + std::to_string(port)).empty(); ++i)
    std::this_thread::sleep_for(std::chrono::milliseconds(100));

  CHECK(answer_of(port, "POST", "/__paperboat/package/install?package=control&version=0.3.1")
            .starts_with("HTTP/1.1 202"));
  int install = 0;
  for (int i = 0; i < 100 && install <= 0; ++i, std::this_thread::sleep_for(std::chrono::milliseconds(100)))
    if (std::ifstream in(child); in) in >> install;
  REQUIRE(install > 0);
  REQUIRE(core::ProcessRunner::is_alive(install));
  ::kill(pid, SIGTERM);  // the server's own stop: what a session's end or `kill` sends
  // gone: reaped (the server is this test's child), or ended and waiting to be (a zombie, which kill(0) still finds)
  const auto gone = [](int p) {
    int status = 0;
    if (::waitpid(p, &status, WNOHANG) == p) return true;
    std::ifstream stat("/proc/" + std::to_string(p) + "/stat");
    std::string id, name, state;
    if (stat >> id >> name >> state) return state == "Z";
    return !core::ProcessRunner::is_alive(p);
  };
  bool server_gone = false, install_gone = false;
  for (int i = 0; i < 50 && !(server_gone && install_gone);
       ++i, std::this_thread::sleep_for(std::chrono::milliseconds(100))) {
    server_gone = server_gone || gone(pid);
    install_gone = install_gone || gone(install);
  }
  CHECK(server_gone);
  CHECK(install_gone);

  core::ProcessRunner::kill_pid(install, SIGKILL, 200);
  core::ProcessRunner::kill_pid(pid, SIGKILL, 200);
  fs::remove_all(root);
}

// Make a package from these… (paperboat#259, #282): the page names files of its folder or hub and the server runs
// `paperboat package make` on them, a dry run for what the dialog shows, then the make itself (into the hub when the page
// works in one, else a folder the user typed). Install it for me now is `package install --from` the made folder, in the
// background as any install; Save as .pbpkg… is `package pack`. A refusal is the CLI's words; only from the page, and
// only the folder's own files.
TEST_CASE("the page server makes a package from the folder's files, installs it and packs it, with the CLI") {
  ix::initNetSystem();
  const fs::path root = fs::temp_directory_path() / ("pb_make_" + std::to_string(::getpid()));
  fs::remove_all(root);
  fs::create_directories(root / "web" / "dist");
  fs::create_directories(root / "engine" / "toolkit");
  fs::create_directories(root / "lib");
  fs::create_directories(root / "out" / "mytools");
  std::ofstream(root / "commands.toml") << "";
  std::ofstream(root / "web" / "dist" / "index.html") << "<!doctype html>";
  std::ofstream(root / "lib" / "tank.pss") << "{}";
  std::ofstream(root / "lib" / "level controller.pss") << "{}";
  std::ofstream(root / "out" / "mytools" / "paperboat-package.toml") << "paperboat-package = 1\n";
  fs::create_directories(root / "elsewhere");  // a package this server's make didn't write
  std::ofstream(root / "elsewhere" / "paperboat-package.toml") << "paperboat-package = 1\n";
  fs::create_directory_symlink(root / "out" / "mytools", root / "linked");  // the made folder by another path
  const fs::path cli = root / "paperboat", said = root / "said";
  std::ofstream(cli)
      << "#!/bin/sh\nprintf '%s\\n' \"$*\" >> " << said.string() << "\ncase \"$1 $2 $3\" in\n"
      << "  \"package make taken\") echo 'a package folder taken is already there' >&2; exit 2 ;;\n"
      << "  \"package make given\") echo '{\"name\":\"given\",\"folder\":\"/x/given\",\"files\":[],\"addons\":[],\"installed\":{\"name\":\"given\",\"version\":\"2.0.0\",\"source\":\"index:paperboat-index\",\"hub\":null}}' ;;\n"
      << "  \"package make dotted\") echo '{\"name\":\"dotted\",\"folder\":\"/x/folder/./dotted/\",\"files\":[],\"addons\":[]}' ;;\n"
      << "  \"package make control\") echo '{\"name\":\"control\",\"folder\":\"/x/control\",\"files\":[],\"addons\":[],\"installed\":{\"name\":\"control\",\"version\":\"1.2.0\",\"source\":\"index:paperboat-index\",\"hub\":null}}' ;;\n"
      << "  \"package make mytools\") case \"$*\" in *--dry-run*) echo '{\"name\":\"mytools\",\"folder\":\"/x/mytools\",\"files\":[],\"addons\":[],\"installed\":null}' ;;\n"
      << "    *) echo '{\"name\":\"mytools\",\"folder\":\"" << (root / "out" / "mytools").string()
      << "\",\"files\":2,\"hub\":null}' ;; esac ;;\n"
      << "  \"package install --from\") echo 'installing mytools 0.1.0' >&2; echo '{'; echo '  \"installed\": [{\"kind\":\"subsystem-library\",\"name\":\"mytools\"}],'; echo '  \"pending\": [],'; echo '  \"skipped\": []'; echo '}' ;;\n"
      << "  \"package pack " << (root / "out" / "mytools").string() << "\") echo 'packed "
      << (root / "mytools-0.1.0.pbpkg").string() << "' ;;\n"
      << "  *) exit 1 ;;\nesac\n";
  fs::permissions(cli, fs::perms::owner_all);
  const int port = test_port();
  const int pid = core::ProcessRunner::run_detached(
      {PAPERBOAT_TEST_CLI, "web", "start", "--port", std::to_string(port), "--folder", root.string()}, root,
      {{"PAPERBOAT_ROOT", root.string()}, {"PAPERBOAT_NO_SCRATCHPAD", "1"}, {"PAPERBOAT_BIN", cli.string()}},
      root / "web.log");
  REQUIRE(pid > 0);
  for (int i = 0; i < 100 && status_of(port, "/", "127.0.0.1:" + std::to_string(port)).empty(); ++i)
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
  const auto body_of = [](const std::string& answer) { return answer.substr(answer.find("\r\n\r\n") + 4); };
  const std::string out = (root / "out").string(), made = (root / "out" / "mytools").string();

  // the dry run: what the dialog shows, the CLI's JSON as it is
  const std::string dry =
      answer_of(port, "POST", "/__paperboat/package/make",
                R"({"name":"mytools","files":["lib/tank.pss","lib/level controller.pss"],"dry":true})");
  CHECK(dry.starts_with("HTTP/1.1 200"));
  CHECK(body_of(dry).find(R"("folder":"/x/mytools")") != std::string::npos);
  // the folder as the CLI worked it out, with a `./` in it (#356): said as it is typed, without
  const std::string dotted =
      answer_of(port, "POST", "/__paperboat/package/make", R"({"name":"dotted","files":["lib/tank.pss"],"dry":true})");
  CHECK(dotted.starts_with("HTTP/1.1 200"));
  CHECK(json::parse(body_of(dotted), nullptr, false).value("folder", "") == "/x/folder/dotted");
  // the name taken: the package of that name you have, as the CLI says it, for the dialog's warning; none, null
  CHECK(json::parse(body_of(dry), nullptr, false).value("installed", json(0)).is_null());
  const json control = json::parse(body_of(answer_of(port, "POST", "/__paperboat/package/make",
                                                     R"({"name":"control","files":["lib/tank.pss"],"dry":true})")),
                                   nullptr, false);
  CHECK(control.value("name", "") == "control");
  REQUIRE(control.is_object());
  CHECK((control.contains("installed") && control["installed"].is_object() &&
         control["installed"].value("source", "") == "index:paperboat-index"));
  const json given = json::parse(body_of(answer_of(port, "POST", "/__paperboat/package/make",
                                                   R"({"name":"given","files":["lib/tank.pss"],"dry":true})")),
                                 nullptr, false);
  CHECK(given.value("installed", json()) ==
        json{{"name", "given"}, {"version", "2.0.0"}, {"source", "index:paperboat-index"}, {"hub", nullptr}});
  // the make: into the folder typed, with the licence
  const std::string make = answer_of(port, "POST", "/__paperboat/package/make",
                                     json{{"name", "mytools"},
                                          {"files", {"lib/tank.pss", "lib/level controller.pss"}},
                                          {"to", out},
                                          {"license", "CC-BY-4.0"}}
                                         .dump());
  CHECK(make.starts_with("HTTP/1.1 200"));
  CHECK(body_of(make).find(made) != std::string::npos);
  // refused by the CLI: its words
  const std::string taken = answer_of(port, "POST", "/__paperboat/package/make",
                                      json{{"name", "taken"}, {"files", {"lib/tank.pss"}}, {"to", out}}.dump());
  CHECK(taken.starts_with("HTTP/1.1 502"));
  CHECK(body_of(taken).find("a package folder taken is already there") != std::string::npos);
  // refused here, the CLI never asked: a file outside the folder or not there, a name that isn't a package's (or would
  // be an option), no files, no folder to make it in (the page isn't in a hub), a licence that would be an option, a GET
  CHECK(answer_of(port, "POST", "/__paperboat/package/make",
                  R"({"name":"mytools","files":["../commands.toml"],"dry":true})")
            .starts_with("HTTP/1.1 400"));
  CHECK(
      answer_of(port, "POST", "/__paperboat/package/make", R"({"name":"mytools","files":["lib/gone.pss"],"dry":true})")
          .starts_with("HTTP/1.1 400"));
  CHECK(answer_of(port, "POST", "/__paperboat/package/make", R"({"name":"--hub","files":["lib/tank.pss"],"dry":true})")
            .starts_with("HTTP/1.1 400"));
  CHECK(
      answer_of(port, "POST", "/__paperboat/package/make", R"({"name":"My Tools","files":["lib/tank.pss"],"dry":true})")
          .starts_with("HTTP/1.1 400"));
  CHECK(answer_of(port, "POST", "/__paperboat/package/make", R"({"name":"mytools","files":[],"dry":true})")
            .starts_with("HTTP/1.1 400"));
  CHECK(answer_of(port, "POST", "/__paperboat/package/make", R"({"name":"mytools","files":["lib/tank.pss"]})")
            .starts_with("HTTP/1.1 400"));
  CHECK(answer_of(port, "POST", "/__paperboat/package/make",
                  json{{"name", "mytools"}, {"files", {"lib/tank.pss"}}, {"to", out}, {"license", "--hub"}}.dump())
            .starts_with("HTTP/1.1 400"));
  CHECK(answer_of(port, "GET", "/__paperboat/package/make").starts_with("HTTP/1.1 405"));

  // Install it for me now: from the made folder, in the background as any install
  const std::string started = answer_of(port, "POST", "/__paperboat/package/install?from=" + made);
  CHECK(started.starts_with("HTTP/1.1 202"));
  const json id = json::parse(body_of(started), nullptr, false);
  REQUIRE(id.contains("id"));
  json state;
  for (int i = 0; i < 100; ++i, std::this_thread::sleep_for(std::chrono::milliseconds(100)))
    if (state = json::parse(
            body_of(answer_of(port, "GET", "/__paperboat/package/install?id=" + std::to_string(id["id"].get<int>()))),
            nullptr, false);
        state.value("state", "") != "working")
      break;
  CHECK(state.value("state", "") == "done");
  // what it put in, from its --json answer read whole, for the made toast (QA on 0.3.1); its line is what it said
  CHECK(state.value("installed", -1) == 1);
  CHECK(state.value("line", "") == "installing mytools 0.1.0");
  CHECK(answer_of(port, "POST", "/__paperboat/package/install?from=" + out)
            .starts_with("HTTP/1.1 400"));  // not a package's folder
  // only a folder this server's make wrote (simplicial#341): another package's folder is refused, never installed
  CHECK(answer_of(port, "POST", "/__paperboat/package/install?from=" + (root / "elsewhere").string())
            .starts_with("HTTP/1.1 400"));

  // Save as .pbpkg…
  const std::string packed =
      answer_of(port, "POST", "/__paperboat/package/pack", json{{"folder", made}, {"to", root.string()}}.dump());
  CHECK(packed.starts_with("HTTP/1.1 200"));
  CHECK(body_of(packed).find("mytools-0.1.0.pbpkg") != std::string::npos);
  CHECK(answer_of(port, "POST", "/__paperboat/package/pack", json{{"folder", out}, {"to", root.string()}}.dump())
            .starts_with("HTTP/1.1 400"));
  CHECK(answer_of(port, "POST", "/__paperboat/package/pack", json{{"folder", made}, {"to", "relative"}}.dump())
            .starts_with("HTTP/1.1 400"));
  CHECK(answer_of(port, "POST", "/__paperboat/package/pack",
                  json{{"folder", (root / "elsewhere").string()}, {"to", root.string()}}.dump())
            .starts_with("HTTP/1.1 400"));
  CHECK(answer_of(port, "POST", "/__paperboat/package/pack",
                  json{{"folder", (root / "linked").string()}, {"to", root.string()}}.dump())
            .starts_with("HTTP/1.1 200"));

  std::ifstream in(said);
  std::vector<std::string> lines;
  for (std::string line; std::getline(in, line);)
    if (line.starts_with("package ")) lines.push_back(line);
  const std::string tank = (root / "lib" / "tank.pss").string(),
                    level = (root / "lib" / "level controller.pss").string();
  CHECK(lines == std::vector<std::string>{
                     "package make mytools " + tank + " " + level + " --dry-run --json",
                     "package make dotted " + tank + " --dry-run --json",
                     "package make control " + tank + " --dry-run --json",
                     "package make given " + tank + " --dry-run --json",
                     "package make mytools " + tank + " " + level + " --to " + out + " --license CC-BY-4.0 --json",
                     "package make taken " + tank + " --to " + out + " --json",
                     "package install --from " + made + " --json",
                     "package pack " + made + " --to " + root.string(),
                     "package pack " + made + " --to " + root.string(),  // the made folder by its symlink: its own path
                 });

  core::ProcessRunner::kill_pid(pid);
  fs::remove_all(root);
}

TEST_CASE("the page server gives the library shelf the subsystems packages installed (paperboat#259)") {
  ix::initNetSystem();
  const fs::path root = fs::temp_directory_path() / ("pb_shelf_" + std::to_string(::getpid()));
  fs::remove_all(root);
  fs::create_directories(root / "web" / "dist");
  fs::create_directories(root / "engine" / "toolkit");
  fs::create_directories(root / "home" / "subsystems" / "mytools");
  std::ofstream(root / "commands.toml") << "";
  std::ofstream(root / "web" / "dist" / "index.html") << "<!doctype html>";
  std::ofstream(root / "home" / "subsystems" / "mytools" / "tank.pss")
      << R"({"paperboat": 1, "kind": "subsystem", "name": "tank"})";
  const int port = test_port();
  const int pid = core::ProcessRunner::run_detached(
      {PAPERBOAT_TEST_CLI, "web", "start", "--port", std::to_string(port), "--folder", root.string()}, root,
      {{"PAPERBOAT_ROOT", root.string()},
       {"PAPERBOAT_NO_SCRATCHPAD", "1"},
       {"PAPERBOAT_HOME", (root / "home").string()},
       {"PAPERBOAT_BIN", "/nonexistent/paperboat"}},
      root / "web.log");
  REQUIRE(pid > 0);
  for (int i = 0; i < 100 && status_of(port, "/", "127.0.0.1:" + std::to_string(port)).empty(); ++i)
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
  const std::string shelf = answer_of(port, "GET", "/__paperboat/subsystems");
  CHECK(shelf.starts_with("HTTP/1.1 200"));
  CHECK(shelf.find(
            R"([{"file":"tank.pss","package":"mytools","pss":{"kind":"subsystem","name":"tank","paperboat":1}}])") !=
        std::string::npos);
  core::ProcessRunner::kill_pid(pid);
  fs::remove_all(root);
}

// A write goes only into the folder or hub this window has open (simplicial#435): the file route resolves `folder=`
// or `hub=` against it and refuses any other place, a folder inside it or around it, one named through `..` or a
// link that leads out, and a path that leaves it; a read is as before. Nothing refused is written.
TEST_CASE("the page server writes a file only in the folder or hub the window has open") {
  ix::initNetSystem();
  const fs::path root = fs::temp_directory_path() / ("pb_write_here_" + std::to_string(::getpid()));
  fs::remove_all(root);
  fs::create_directories(root / "web" / "dist");
  fs::create_directories(root / "engine" / "toolkit");
  fs::create_directories(root / "home");
  fs::create_directories(root / "ws" / "sub");
  fs::create_directories(root / "other");
  fs::create_directories(root / "hub");
  std::ofstream(root / "commands.toml") << "";
  std::ofstream(root / "web" / "dist" / "index.html") << "<!doctype html>";
  std::ofstream(root / "other" / "kept.psf") << "{\"kept\": true}";
  fs::create_directory_symlink(root / "ws", root / "ws-link");  // the open folder by another name
  fs::create_directory_symlink(root / "other", root / "other-link");  // another folder by a name of its own
  fs::create_directory_symlink(root / "other", root / "ws" / "out");  // a link in the open folder that leads out
  const fs::path cli = root / "paperboat";
  std::ofstream(cli) << "#!/bin/sh\ncase \"$1 $2\" in\n"
                     << "  \"hub list\") echo '[{\"id\":\"h1\",\"name\":\"Notes\",\"path\":\""
                     << (root / "hub").string() << "\"}]' ;;\n"
                     << "  *) exit 1 ;;\nesac\n";
  fs::permissions(cli, fs::perms::owner_all);
  const int port = test_port();
  const int pid = core::ProcessRunner::run_detached(
      {PAPERBOAT_TEST_CLI, "web", "start", "--port", std::to_string(port), "--folder", (root / "ws").string()}, root,
      {{"PAPERBOAT_ROOT", root.string()},
       {"PAPERBOAT_NO_SCRATCHPAD", "1"},
       {"PAPERBOAT_HOME", (root / "home").string()},
       {"PAPERBOAT_BIN", cli.string()}},
      root / "web.log");
  REQUIRE(pid > 0);
  for (int i = 0; i < 100 && status_of(port, "/", "127.0.0.1:" + std::to_string(port)).empty(); ++i)
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
  const auto write = [&](const std::string& where, const std::string& path) {
    return answer_of(port, "POST", "/__paperboat/hub/file?" + where + "&path=" + path, "{}");
  };
  const auto refused = [](const std::string& answer) {
    return answer.starts_with("HTTP/1.1 403") &&
           answer.find("X-Paperboat-Msg: simplicial.msg.not-this-folder") != std::string::npos;
  };
  const std::string ws = "folder=" + (root / "ws").string();

  // the open folder, also by a link to it: written
  CHECK(write(ws, "a.psf").starts_with("HTTP/1.1 200"));
  CHECK(fs::is_regular_file(root / "ws" / "a.psf"));
  CHECK(write("folder=" + (root / "ws-link").string(), "b.psf").starts_with("HTTP/1.1 200"));
  CHECK(fs::is_regular_file(root / "ws" / "b.psf"));
  CHECK(write(ws, "sub/c.psf").starts_with("HTTP/1.1 200"));

  // another folder: by its name, through `..`, through a link, inside the open one or around it; and a hub not open
  for (const std::string& where :
       {"folder=" + (root / "other").string(), "folder=" + (root / "ws" / ".." / "other").string(),
        "folder=" + (root / "other-link").string(), "folder=" + (root / "ws" / "out").string(),
        "folder=" + (root / "ws" / "sub").string(), "folder=" + root.string(), std::string("hub=h1")}) {
    INFO(where);
    CHECK(refused(write(where, "x.psf")));
    CHECK(refused(write(where, "screenshots%2Fx.scene.toml")));
  }
  CHECK_FALSE(fs::exists(root / "other" / "x.psf"));
  CHECK_FALSE(fs::exists(root / "ws" / "sub" / "x.psf"));
  CHECK_FALSE(fs::exists(root / "x.psf"));
  CHECK_FALSE(fs::exists(root / "hub" / "x.psf"));
  CHECK_FALSE(fs::exists(root / "other" / "screenshots"));
  // a relative folder: never a place
  CHECK(write("folder=ws", "x.psf").starts_with("HTTP/1.1 4"));
  CHECK_FALSE(fs::exists(root / "ws" / "x.psf"));
  // a path that leaves the open folder, by `..` or by its link out: refused, the file there as it was
  CHECK(write(ws, "..%2Fother%2Fkept.psf").starts_with("HTTP/1.1 4"));
  CHECK(write(ws, "out%2Fkept.psf").starts_with("HTTP/1.1 4"));
  CHECK(write(ws, "out%2Fscreenshots%2Fx.scene.toml").starts_with("HTTP/1.1 4"));
  std::ifstream kept(root / "other" / "kept.psf");
  CHECK(std::string(std::istreambuf_iterator<char>(kept), {}) == "{\"kept\": true}");

  std::ofstream(root / "ws" / "note.md") << "# Read me";
  const auto preview = "/__paperboat/hub/preview?" + ws + "&path=";
  CHECK(answer_of(port, "GET", preview + "note.md").ends_with("# Read me"));
  CHECK(answer_of(port, "POST", preview + "note.md", "changed").starts_with("HTTP/1.1 405"));
  CHECK(answer_of(port, "GET", preview + "out%2Fkept.psf").starts_with("HTTP/1.1 404"));
  CHECK(refused(
      answer_of(port, "GET", "/__paperboat/hub/preview?folder=" + (root / "other").string() + "&path=kept.psf")));

  // a read is as before: a flow in another folder still reads
  CHECK(answer_of(port, "GET", "/__paperboat/hub/file?folder=" + (root / "other").string() + "&path=kept.psf")
            .starts_with("HTTP/1.1 200"));

  // the window opens the hub: its files are written, the folder's no more
  CHECK(answer_of(port, "POST", "/__paperboat/workspace", R"({"hub":"h1"})").starts_with("HTTP/1.1 200"));
  CHECK(write("hub=h1", "n.psf").starts_with("HTTP/1.1 200"));
  CHECK(fs::is_regular_file(root / "hub" / "n.psf"));
  CHECK(write("folder=" + (root / "hub").string(), "m.psf").starts_with("HTTP/1.1 200"));
  CHECK(refused(write(ws, "y.psf")));
  // nothing open (Close folder): nothing is written
  CHECK(answer_of(port, "POST", "/__paperboat/workspace", "{}").starts_with("HTTP/1.1 200"));
  CHECK(refused(write("hub=h1", "z.psf")));
  CHECK(refused(write(ws, "z.psf")));
  CHECK_FALSE(fs::exists(root / "hub" / "z.psf"));
  CHECK_FALSE(fs::exists(root / "ws" / "z.psf"));

  core::ProcessRunner::kill_pid(pid);
  fs::remove_all(root);
}
// Save results… (simplicial#554): the page server never writes a results file over another one unasked, nor over a
// read-only one; a refused or failed save leaves the file as it was and no temporary file, and says nothing of one.
TEST_CASE("Save results asks before it replaces a file, refuses a read-only one and names no temporary file (#554)") {
  ix::initNetSystem();
  const fs::path root = fs::temp_directory_path() / ("pb_save_results_" + std::to_string(::getpid()));
  fs::remove_all(root);
  fs::create_directories(root / "web" / "dist");
  fs::create_directories(root / "engine" / "toolkit");
  fs::create_directories(root / "ws" / "locked");
  const fs::path spool = root / "home" / "cache" / "simplicial" / "runs" / "run-1.pbr";  // a run's results, as a folder
  fs::create_directories(spool);
  std::ofstream(spool / "manifest.toml") << "kind = \"results\"\n";
  std::ofstream(root / "commands.toml") << "";
  std::ofstream(root / "web" / "dist" / "index.html") << "<!doctype html>";
  const int port = test_port();
  const int pid = core::ProcessRunner::run_detached(
      {PAPERBOAT_TEST_CLI, "web", "start", "--port", std::to_string(port), "--folder", (root / "ws").string()}, root,
      {{"PAPERBOAT_ROOT", root.string()},
       {"PAPERBOAT_NO_SCRATCHPAD", "1"},
       {"PAPERBOAT_HOME", (root / "home").string()},
       {"PAPERBOAT_BIN", "/nonexistent/paperboat"}},
      root / "web.log");
  REQUIRE(pid > 0);
  for (int i = 0; i < 100 && status_of(port, "/", "127.0.0.1:" + std::to_string(port)).empty(); ++i)
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
  const auto save = [&](const std::string& path, const std::string& extra = "") {
    return answer_of(port, "POST", "/__paperboat/results/save?folder=" + (root / "ws").string() + "&path=" + path,
                     R"({"run":"run-1.pbr")" + extra + "}");
  };
  const auto said = [](const std::string& answer, int status, const std::string& id) {
    return answer.starts_with("HTTP/1.1 " + std::to_string(status)) &&
           answer.find("X-Paperboat-Msg: " + id) != std::string::npos;
  };
  const auto text = [](const fs::path& file) {
    std::ifstream in(file, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), {});
  };
  const fs::path file = root / "ws" / "runs" / "a.pbr";

  // a new name: written, as a zip
  CHECK(save("runs%2Fa.pbr").starts_with("HTTP/1.1 200"));
  CHECK(text(file).starts_with("PK"));
  // a name of 255 bytes, the longest a disk takes: its temporary name is no longer than that (#574)
  const std::string longest = std::string(251, 'x') + ".pbr";
  CHECK(save("runs%2F" + longest).starts_with("HTTP/1.1 200"));
  CHECK(text(root / "ws" / "runs" / longest).starts_with("PK"));
  fs::remove(root / "ws" / "runs" / longest);
  // the same name again: it says the file is there and writes nothing, whether `replace` is absent or false
  {
    std::ofstream(file, std::ios::binary | std::ios::trunc) << "an earlier run";
  }
  CHECK(said(save("runs%2Fa.pbr"), 409, "simplicial.msg.results-exists"));
  CHECK(said(save("runs%2Fa.pbr", R"(,"replace":false)"), 409, "simplicial.msg.results-exists"));
  CHECK(text(file) == "an earlier run");
  // told to replace: written over
  CHECK(save("runs%2Fa.pbr", R"(,"replace":true)").starts_with("HTTP/1.1 200"));
  CHECK(text(file).starts_with("PK"));
  // a read-only file: refused whether or not it is told to replace, and left as it was
  {
    std::ofstream(file, std::ios::binary | std::ios::trunc) << "an earlier run";
  }
  fs::permissions(file, fs::perms::owner_read | fs::perms::group_read | fs::perms::others_read);
  CHECK(said(save("runs%2Fa.pbr"), 403, "simplicial.msg.file-read-only"));
  CHECK(said(save("runs%2Fa.pbr", R"(,"replace":true)"), 403, "simplicial.msg.file-read-only"));
  CHECK(text(file) == "an earlier run");
  // the same through the subset path (some monitors): it asks first too
  CHECK(said(save("runs%2Fa.pbr", R"(,"monitors":["scope"])"), 403, "simplicial.msg.file-read-only"));
  fs::permissions(file, fs::perms::owner_write, fs::perm_options::add);

  // a results file written over keeps the mode it had (#608)
  const fs::perms mine = fs::perms::owner_read | fs::perms::owner_write;
  fs::permissions(file, mine);
  CHECK(save("runs%2Fa.pbr", R"(,"replace":true)").starts_with("HTTP/1.1 200"));
  CHECK((fs::status(file).permissions() == mine));

  // Save and Save as, a flow, a subsystem file and a screenshot, by one route (#608): a new one gets the mode a new
  // file gets, one written over keeps its mode, and a read-only one is refused and left as it was
  const auto post = [&](const std::string& path, const std::string& body) {
    return answer_of(port, "POST", "/__paperboat/hub/file?folder=" + (root / "ws").string() + "&path=" + path, body);
  };
  std::ofstream(root / "usual") << "as any new file";
  const fs::perms usual = fs::status(root / "usual").permissions();
  for (const std::string name : {"f.psf", "f.pss", "screenshots/f.scene.toml"}) {
    INFO(name);
    const fs::path at = root / "ws" / name;
    CHECK(post(name, "one").starts_with("HTTP/1.1 200"));
    CHECK((fs::status(at).permissions() == usual));
    for (const fs::perms kept : {mine, mine | fs::perms::owner_exec | fs::perms::group_exec}) {
      fs::permissions(at, kept);
      CHECK(post(name, "two").starts_with("HTTP/1.1 200"));
      CHECK(text(at) == "two");
      CHECK((fs::status(at).permissions() == kept));
    }
    const fs::perms locked = fs::perms::owner_read | fs::perms::group_read | fs::perms::others_read;
    fs::permissions(at, locked);
    const std::string refused = post(name, "three");
    CHECK(said(refused, 403, "simplicial.msg.file-read-only"));
    CHECK(refused.find(at.filename().string() + " is read-only") != std::string::npos);
    CHECK(text(at) == "two");
    CHECK((fs::status(at).permissions() == locked));
    CHECK_FALSE(fs::exists(at.string() + ".saving"));
  }

  // a backslash is no folder mark: nothing is written under a name that has one
  CHECK(save("runs%5Cb.pbr").starts_with("HTTP/1.1 400"));
  CHECK_FALSE(fs::exists(root / "ws" / "runs\\b.pbr"));

  // a range with no sample in it isn't saved: it says so, and no file is written (#574)
  {
    namespace pbr = paperboat::pbr;
    pbr::ResultsWriter w(spool.parent_path() / "run-2.pbr", pbr::parse_manifest(R"(
kind = "results"
[[results.table]]
id = "main"
[[results.signal]]
id = "scope.a"
table = "main"
[[results.signal]]
id = "time.in"
table = "main"
)"));
    auto& rows = w.open_table("main", {"t", "scope.a", "time.in"});
    for (const double t : {0.0, 1.0, 2.0, 5.0}) rows.append({t, 2 * t, t});
    rows.append({6.0, {}, 6.0});  // the other monitor's alone
    w.close(pbr::Form::folder);
  }
  const auto part = [&](const std::string& range) {
    return answer_of(port, "POST", "/__paperboat/results/save?folder=" + (root / "ws").string() + "&path=part.pbr",
                     R"({"run":"run-2.pbr","range":)" + range + "}");
  };
  const std::string none = part("[3, 4.5]");
  CHECK(said(none, 400, "simplicial.msg.results-no-samples"));
  CHECK(none.find("No samples between 3 and 4.5 s") != std::string::npos);
  CHECK_FALSE(fs::exists(root / "ws" / "part.pbr"));
  CHECK(said(part(R"([5.5, 6.5],"monitors":["scope"])"), 400, "simplicial.msg.results-no-samples"));
  CHECK_FALSE(fs::exists(root / "ws" / "part.pbr"));
  CHECK(part("[1, 2]").starts_with("HTTP/1.1 200"));
  CHECK(paperboat::pbr::Results::open(root / "ws" / "part.pbr").series("scope.a").t == std::vector<double>{1.0, 2.0});

  // a failed write says why, in the user's words: no temporary file, and none left behind
  if (::geteuid() != 0) {  // root writes anywhere
    fs::permissions(root / "ws" / "locked", fs::perms::owner_read | fs::perms::owner_exec);
    const std::string failed = save("locked%2Fc.pbr");
    CHECK(failed.starts_with("HTTP/1.1 500"));
    CHECK(failed.find("Couldn't save locked/c.pbr: this folder is read-only") != std::string::npos);
    CHECK(failed.find("zipping") == std::string::npos);
    // through the subset path, into a folder it would make there, and a flow: the same words
    CHECK(said(save("locked%2Fc.pbr", R"(,"parameters":false)"), 500, "simplicial.msg.folder-read-only"));
    CHECK(said(save("locked%2Fnew%2Fc.pbr"), 500, "simplicial.msg.folder-read-only"));
    CHECK(said(answer_of(port, "POST",
                         "/__paperboat/hub/file?folder=" + (root / "ws").string() + "&path=locked%2Ff.psf", "{}"),
               500, "simplicial.msg.folder-read-only"));
    CHECK(failed.find(root.string()) == std::string::npos);
    fs::permissions(root / "ws" / "locked", fs::perms::owner_all);
    CHECK(fs::is_empty(root / "ws" / "locked"));
  }
  // a file where the folder should be: the system's own words
  CHECK(save("part.pbr%2Fd.pbr").find("Couldn't save part.pbr/d.pbr: Not a directory") != std::string::npos);
  // nothing but the files asked for is left in runs/
  std::vector<std::string> left;
  for (const auto& e : fs::directory_iterator(root / "ws" / "runs")) left.push_back(e.path().filename().string());
  CHECK(left == std::vector<std::string>{"a.pbr"});

  core::ProcessRunner::kill_pid(pid);
  fs::remove_all(root);
}

// Why a write failed (write_failure.hpp, #574): what the system answers in that folder, and the words for it.
TEST_CASE("a write that fails says the folder is read-only, the disk is full, or what the system says") {
  const fs::path dir = fs::temp_directory_path() / ("pb_write_failure_" + std::to_string(::getpid()));
  fs::create_directories(dir);
  CHECK_FALSE(core::why_not_written(dir, 1));
  CHECK(core::why_not_written(dir, std::numeric_limits<std::uintmax_t>::max()) == std::errc::no_space_on_device);
  CHECK(core::why_not_written(dir / "gone", 1) == std::errc::no_such_file_or_directory);
  if (::geteuid() != 0) {  // root writes anywhere
    fs::permissions(dir, fs::perms::owner_read | fs::perms::owner_exec);
    CHECK(core::why_not_written(dir, 1) == std::errc::permission_denied);
    fs::permissions(dir, fs::perms::owner_all);
  }
  CHECK(fs::is_empty(dir));
  // a file where a folder should be: "not a directory" on every system, the last folder as one above it
  std::ofstream(dir / "file") << "x";
  CHECK(core::make_folders(dir / "file") == std::errc::not_a_directory);
  CHECK(core::make_folders(dir / "file" / "below") == std::errc::not_a_directory);
  CHECK_FALSE(core::make_folders(dir / "a" / "b"));
  CHECK(fs::is_directory(dir / "a" / "b"));
  fs::remove_all(dir);

  const auto words = [](std::error_code why) { return std::string(core::cant_write("x.pbr", why).what()); };
  CHECK(words(std::make_error_code(std::errc::permission_denied)) == "Couldn't save x.pbr: this folder is read-only");
  CHECK(words(std::make_error_code(std::errc::read_only_file_system)) ==
        "Couldn't save x.pbr: this folder is read-only");
  CHECK(words(std::make_error_code(std::errc::no_space_on_device)) == "Couldn't save x.pbr: the disk is full");
  CHECK(words(std::make_error_code(std::errc::io_error)) ==
        "Couldn't save x.pbr: " + std::make_error_code(std::errc::io_error).message());
  CHECK(words({}) == "Couldn't save x.pbr: the write failed");
}
#endif
