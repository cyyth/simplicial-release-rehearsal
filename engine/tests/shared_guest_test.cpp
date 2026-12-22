// What a guest of a shared hub may do through the page server (Paperboat's gateway in front of it): change nothing in the
// folders hub.toml names as the hub's own packages, in any way TOML writes them (Malachite refuses the same folders), on
// every route that writes, and see the flows saved on the built-in Scratchpad listed without a warning.

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

#include "paperboat/core/process.hpp"

#ifdef PAPERBOAT_TEST_CLI

namespace core = paperboat::core;
namespace fs = std::filesystem;
using json = nlohmann::json;

namespace {

constexpr const char* kFlow = R"({"paperboat":1,"station":{"name":"scratchpad"},"flow":{"nodes":[],"edges":[]}})";

struct Reply {
  int status = 0;
  std::string body;
};

// One request to the page server on 127.0.0.1:`port` as the gateway sends a guest's, from the page.
Reply ask(int port, const std::string& method, const std::string& target, const std::string& body = "") {
  const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  addr.sin_port = htons(static_cast<uint16_t>(port));
  addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  std::string out;
  if (::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof addr) == 0) {
    const std::string req = method + " " + target + " HTTP/1.1\r\nHost: 127.0.0.1:" + std::to_string(port) +
                            "\r\nX-Paperboat-Gateway: guest-token\r\nX-Paperboat-Hub-Id: lab\r\n"
                            "X-Paperboat-Hub-Name: Lab\r\nX-Paperboat-Session-Id: s1\r\nX-Paperboat-Person-Id: p1\r\n"
                            "X-Paperboat-Person-Name: Ada\r\nX-Paperboat-Page: 1\r\nContent-Type: application/json\r\n"
                            "Content-Length: " +
                            std::to_string(body.size()) + "\r\nConnection: close\r\n\r\n" + body;
    (void)::send(fd, req.data(), req.size(), 0);
    char buf[4096];
    for (ssize_t n; (n = ::recv(fd, buf, sizeof buf, 0)) > 0;) out.append(buf, static_cast<std::size_t>(n));
  }
  ::close(fd);
  Reply reply;
  if (out.starts_with("HTTP/1.1 ")) reply.status = std::atoi(out.c_str() + 9);
  if (const auto at = out.find("\r\n\r\n"); at != std::string::npos) reply.body = out.substr(at + 4);
  return reply;
}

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

// A page server on a hub of its own with a guest's token, and the guests' requests to it. hub.toml is read at every
// request, so a test rewrites it between them.
struct SharedHub {
  fs::path root, hub;
  int port = 0;
  int pid = 0;
  int windows = 0;

  SharedHub() {
    root = fs::temp_directory_path() / ("pb_shared_guest_" + std::to_string(::getpid()));
    fs::remove_all(root);
    fs::create_directories(root / "web" / "dist");
    fs::create_directories(root / "engine" / "toolkit");
    std::ofstream(root / "commands.toml") << "";
    std::ofstream(root / "web" / "dist" / "index.html") << "<!doctype html>";
    hub = fs::weakly_canonical(root / "hub");
    fs::create_directories(hub / ".paperboat");
    // the stand-in for `paperboat hub list --json`: this hub is the hub the guests were let into
    const fs::path cli = root / "paperboat";
    std::ofstream(cli)
        << "#!/bin/sh\ncase \"$*\" in\n  \"hub list --json\") echo '[{\"id\":\"lab\",\"name\":\"Lab\",\"path\":"
        << json(hub.string()).dump() << "}]' ;;\n  *) exit 1 ;;\nesac\n";
    fs::permissions(cli, fs::perms::owner_all);
    port = 24000 + static_cast<int>(std::chrono::steady_clock::now().time_since_epoch().count() % 900);
    pid = core::ProcessRunner::run_detached(
        {PAPERBOAT_TEST_CLI, "web", "start", "--port", std::to_string(port), "--folder", hub.string()}, root,
        {{"PAPERBOAT_ROOT", root.string()},
         {"PAPERBOAT_NO_SCRATCHPAD", "1"},
         {"PAPERBOAT_BIN", cli.string()},
         {"PAPERBOAT_GATEWAY_TOKEN", "guest-token"}},
        root / "web.log");
    REQUIRE(pid > 0);
    for (int i = 0; i < 100 && !connects(port); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(100));
    REQUIRE(connects(port));
  }
  ~SharedHub() {
    core::ProcessRunner::kill_pid(pid);
    fs::remove_all(root);
  }

  void toml(const std::string& text) const {
    fs::create_directories(hub / ".paperboat");
    fs::remove_all(hub / ".paperboat" / "hub.toml");
    std::ofstream(hub / ".paperboat" / "hub.toml") << text;
  }
  // a flow of the hub, as a person made it
  void flow(const std::string& rel, const std::string& text = kFlow) const {
    fs::create_directories((hub / rel).parent_path());
    std::ofstream(hub / rel) << text;
  }
  const std::string at = "/__paperboat/hub/";
  Reply write(const std::string& rel) const { return ask(port, "POST", at + "file?hub=lab&path=" + rel, kFlow); }
  Reply read(const std::string& rel) const { return ask(port, "GET", at + "file?hub=lab&path=" + rel); }
  // a live-room route (join, steps, save…) on a flow, from a window of its own
  Reply live(const std::string& route, const std::string& rel) {
    return ask(port, "POST", at + "live?hub=lab&path=" + rel,
               json{{"route", route}, {"window", "w" + std::to_string(windows++)}}.dump());
  }
};

// The ways TOML writes a package's folder (and the ones Malachite and the CLI do), each with the folders it names.
struct Form {
  const char* name;
  std::string toml;
  std::vector<std::string> folders;
};

const std::string kHead = "schema = 3\nid = \"lab\"\nname = \"Lab\"\n";

std::vector<Form> forms() {
  return {
      {"an inline table, as Malachite writes it",
       "[packages]\nmytools = { path = \"customtools/mytools\" }\n",
       {"customtools/mytools"}},
      {"a [packages.x] table", "[packages.other]\npath = \"tools2/other\"\n", {"tools2/other"}},
      {"a dotted key in the table", "[packages]\nmytools.path = \"tools3/dotted\"\n", {"tools3/dotted"}},
      {"a dotted key from the top", "packages.mytools.path = \"tools4/top\"\n", {"tools4/top"}},
      {"quoted keys",
       "[packages]\n\"quoted name\" = { \"path\" = \"tools5/quoted\" }\n'single' = { 'path' = 'tools6/single' }\n"
       "[packages.\"dotted.name\"]\n\"path\" = \"tools7/name\"\n",
       {"tools5/quoted", "tools6/single", "tools7/name"}},
      {"single and double quotes",
       "[packages]\na = { path = 'tools8/literal' }\nb = { path = \"tools9/basic\" }\n",
       {"tools8/literal", "tools9/basic"}},
      {"a trailing comment, and a table with one",
       "[packages]\nmytools = { path = \"tools10/commented\" } # path = \"not/this\"\n[packages.other] # another\n"
       "path = \"tools11/also\" # done\n",
       {"tools10/commented", "tools11/also"}},
      {"a # inside the string", "[packages]\nx = { path = \"tools12/has#hash\" }\n", {"tools12/has#hash"}},
      {"a multi-line literal string", "[packages.ml]\npath = '''tools13/ml'''\n", {"tools13/ml"}},
      {"an array of tables", "[[packages.list]]\npath = \"tools14/list\"\n", {"tools14/list"}},
      {"./ and a trailing slash", "[packages]\nx = { path = \"./tools15//dot/\" }\n", {"tools15/dot"}},
      {"a key that only ends in path", "[packages]\nx = { install_path = \"tools16/ends\" }\n", {"tools16/ends"}},
      {"an array of paths", "[packages]\nx = { paths = [\"tools17/a\", \"tools18/b\"] }\n", {"tools17/a", "tools18/b"}},
      {"packages and a folder under a package", "[packages]\nx = { path = \"tools19/up\" }\n", {"tools19/up/deeper"}},
      {"a table under a path key",
       "[packages]\nx = { path = { dir = \"tools20/dir\" } }\n[packages.y.path]\ndir = \"tools21/sub\"\nlist = [\"tools22/in\"]\n",
       {"tools20/dir", "tools21/sub", "tools22/in"}},
  };
}

}  // namespace

TEST_CASE("a guest changes nothing in a folder hub.toml names as a package, in any form, on every route that writes") {
  SharedHub shared;
  for (const auto& form : forms()) {
    INFO(form.name);
    shared.toml(kHead + form.toml);
    for (const auto& folder : form.folders) {
      INFO(folder);
      shared.flow(folder + "/live.psf");
      shared.flow(folder + "/steps.psf");
      shared.flow(folder + "/other.psf");
      CHECK(shared.write(folder + "/write.psf").status == 403);
      CHECK_FALSE(fs::exists(shared.hub / folder / "write.psf"));
      CHECK(shared.live("join", folder + "/live.psf").status == 403);
      CHECK(shared.live("steps", folder + "/steps.psf").status == 403);
      CHECK(shared.live("save", folder + "/steps.psf").status == 403);
      CHECK(shared.live("leave", folder + "/steps.psf").status == 403);
      // what is only read there stays readable, as in Malachite
      CHECK(shared.read(folder + "/other.psf").status == 200);
    }
    // a folder it doesn't name is the guest's: written, joined, and a route that needs a room says so
    shared.flow("free/live.psf");
    shared.flow("free/steps.psf");
    CHECK(shared.write("free/write.psf").status == 200);
    CHECK(shared.live("join", "free/live.psf").status == 200);
    CHECK(shared.live("steps", "free/steps.psf").status == 412);
    CHECK(shared.live("save", "free/steps.psf").status == 412);
    fs::remove_all(shared.hub / "free");
    for (const auto& folder : form.folders) fs::remove_all(shared.hub / fs::path(folder).begin()->string());
  }
}

TEST_CASE("a declared package folder is protected however it is spelled, and whether or not it is there yet") {
  SharedHub shared;
  const std::string absolute = shared.hub.generic_string() + "/ghost/pkg/";
  const std::vector<std::string> spellings = {"ghost/pkg",   "ghost/pkg/",      "./ghost/pkg/", "ghost//pkg//",
                                              "ghost/pkg/.", "ghost/x/../pkg/", "ghost/./pkg",  "ghost/pkg//.//",
                                              "GHOST/Pkg/",  absolute};
  for (const bool there : {false, true}) {
    for (const auto& spelling : spellings) {
      INFO(spelling << (there ? " (the folder is there)" : " (the folder is not there)"));
      fs::remove_all(shared.hub / "ghost");
      if (there) {
        shared.flow("ghost/pkg/live.psf");
        shared.flow("ghost/pkg/steps.psf");
      }
      shared.toml(kHead + "[packages]\nghost = { path = \"" + spelling + "\" }\n");
      CHECK(shared.write("ghost/pkg/x.psf").status == 403);
      CHECK(shared.write("ghost/pkg/new/x.psf").status == 403);
      CHECK_FALSE(fs::exists(shared.hub / "ghost" / "pkg" / "x.psf"));
      CHECK_FALSE(fs::exists(shared.hub / "ghost" / "pkg" / "new"));
      CHECK(shared.live("join", "ghost/pkg/live.psf").status == 403);
      CHECK(shared.live("steps", "ghost/pkg/steps.psf").status == 403);
      // a neighbour whose name starts the same is the guest's
      CHECK(shared.write("ghost/pkg2/x.psf").status == 200);
      CHECK(shared.write("ghost/other/x.psf").status == 200);
    }
  }
  // and the request may be spelled as it likes too
  shared.toml(kHead + "[packages]\nghost = { path = \"ghost/pkg\" }\n");
  fs::remove_all(shared.hub / "ghost");
  for (const std::string spelling :
       {"ghost//pkg/x.psf", "ghost/./pkg/x.psf", "ghost/x/../pkg/x.psf", "GHOST/PKG/x.psf"}) {
    INFO(spelling);
    CHECK(shared.write(spelling).status == 403);
    CHECK_FALSE(fs::exists(shared.hub / "ghost" / "pkg"));
  }
}

TEST_CASE("a guest's writes into packages/ are refused whatever hub.toml says, and the index packages name no folder") {
  SharedHub shared;
  shared.flow("packages/mytools/live.psf");
  shared.flow("flows/live.psf");
  shared.flow("customtools/mytools/live.psf");
  // no hub.toml at all: nothing declared
  fs::remove_all(shared.hub / ".paperboat");
  CHECK(shared.write("packages/mytools/write.psf").status == 403);
  CHECK(shared.live("join", "packages/mytools/live.psf").status == 403);
  CHECK(shared.write("customtools/mytools/write.psf").status == 200);
  CHECK(shared.write("flows/write.psf").status == 200);
  // an index package ("^0.2") and the rest of the settings: no folder
  shared.toml(kHead + "[packages]\noptimization = \"^0.2\"\n[history]\nkeep = 5\n");
  CHECK(shared.write("customtools/mytools/again.psf").status == 200);
  CHECK(shared.live("join", "flows/live.psf").status == 200);
  CHECK(shared.write("packages/mytools/again.psf").status == 403);
  // an empty file reads as nothing declared
  shared.toml("");
  CHECK(shared.write("customtools/mytools/empty.psf").status == 200);
}

TEST_CASE("a guest writes nowhere when hub.toml can't be read or isn't TOML: any folder might be a package") {
  SharedHub shared;
  shared.flow("flows/live.psf");
  shared.flow("flows/other.psf");
  CHECK(shared.write("flows/before.psf").status == 200);
  // not TOML: an unclosed table and an inline table
  for (const std::string& broken :
       {std::string("[packages\nmytools = { path = \"customtools/mytools\" }\n"),
        std::string("[packages]\nmytools = { path = \"customtools/mytools\"\n"),
        std::string("[packages]\nmytools = { path = customtools/mytools }\n"),
        std::string("[packages]\nmytools = { path = \"a\" }\n[packages]\n"),  // a table twice
        std::string("\xff\xfe[packages]\n", 13)}) {  // not UTF-8
    INFO(broken);
    shared.toml(kHead + broken);
    CHECK(shared.write("flows/after.psf").status == 403);
    CHECK_FALSE(fs::exists(shared.hub / "flows" / "after.psf"));
    CHECK(shared.live("join", "flows/live.psf").status == 403);
    CHECK(shared.read("flows/other.psf").status == 200);  // reading is not writing
  }
  // not a file it can read: a folder where the file should be
  fs::remove_all(shared.hub / ".paperboat" / "hub.toml");
  fs::create_directories(shared.hub / ".paperboat" / "hub.toml");
  CHECK(shared.write("flows/after.psf").status == 403);
  CHECK(shared.live("join", "flows/live.psf").status == 403);
  // a link that leads nowhere is a hub.toml that is there and can't be read, not one that isn't
  fs::remove_all(shared.hub / ".paperboat" / "hub.toml");
  fs::create_symlink(shared.root / "nowhere.toml", shared.hub / ".paperboat" / "hub.toml");
  CHECK(shared.write("flows/after.psf").status == 403);
  CHECK_FALSE(fs::exists(shared.hub / "flows" / "after.psf"));
  CHECK(shared.live("join", "flows/live.psf").status == 403);
  CHECK(shared.read("flows/other.psf").status == 200);
  // one that leads to a file is read as the file is
  std::ofstream(shared.root / "linked.toml") << kHead << "[packages]\nx = { path = \"customtools/mytools\" }\n";
  fs::remove_all(shared.hub / ".paperboat" / "hub.toml");
  fs::create_symlink(shared.root / "linked.toml", shared.hub / ".paperboat" / "hub.toml");
  CHECK(shared.write("flows/after.psf").status == 200);
  CHECK(shared.write("customtools/mytools/after.psf").status == 403);
  // and readable again: the guests are let back in
  shared.toml(kHead);
  CHECK(shared.write("flows/again.psf").status == 200);
}

TEST_CASE(
    "a folder that only has .malachite/hub.toml is no hub: a plain folder to a guest, its declarations protect nothing") {
  SharedHub shared;
  fs::remove_all(shared.hub / ".paperboat");
  fs::create_directories(shared.hub / ".malachite");
  std::ofstream(shared.hub / ".malachite" / "hub.toml")
      << kHead
      << "[packages]\nmytools = { path = \"customtools/mytools\" }\n[packages.other]\npath = \"tools2/other\"\n";
  shared.flow("customtools/mytools/live.psf");
  shared.flow("tools2/other/live.psf");
  CHECK(shared.write("customtools/mytools/write.psf").status == 200);
  CHECK(shared.write("tools2/other/write.psf").status == 200);
  CHECK(shared.live("join", "customtools/mytools/live.psf").status == 200);
  // what is a plain folder's to a guest, nothing else: packages/ and a dot folder (the old one too) are not theirs
  CHECK(shared.write("packages/mytools/write.psf").status == 403);
  CHECK(shared.write(".malachite/hub.toml").status == 403);
  CHECK(shared.read(".malachite/hub.toml").status == 403);
  // and the same declarations in the folder #653 names are a hub's: refused
  fs::create_directories(shared.hub / ".paperboat");
  fs::copy_file(shared.hub / ".malachite" / "hub.toml", shared.hub / ".paperboat" / "hub.toml");
  CHECK(shared.write("customtools/mytools/again.psf").status == 403);
  CHECK(shared.write("tools2/other/again.psf").status == 403);
}

TEST_CASE("a path that is the hub itself names all of it; one that leaves it, or says nothing, names nothing in it") {
  SharedHub shared;
  shared.flow("flows/live.psf");
  for (const std::string whole : {".", "./", "flows/.."}) {
    INFO(whole);
    shared.toml(kHead + "[packages]\nx = { path = \"" + whole + "\" }\n");
    CHECK(shared.write("flows/write.psf").status == 403);
    CHECK(shared.live("join", "flows/live.psf").status == 403);
  }
  for (const std::string nothing : {"../outside", "/somewhere/else", ""}) {
    INFO(nothing);
    shared.toml(kHead + "[packages]\nx = { path = \"" + nothing + "\" }\n");
    CHECK(shared.write("flows/write.psf").status == 200);
  }
}

TEST_CASE("a guest changes nothing in a package folder that is a link, nor through one") {
  SharedHub shared;
  shared.flow("real/live.psf");
  fs::create_directory_symlink(shared.hub / "real", shared.hub / "linked");
  // hub.toml names the link: the folder it leads to is the package's
  shared.toml(kHead + "[packages]\nx = { path = \"linked\" }\n");
  CHECK(shared.write("real/write.psf").status == 403);
  CHECK(shared.write("linked/write.psf").status == 403);
  CHECK(shared.live("join", "real/live.psf").status == 403);
  // hub.toml names the folder: the link into it is no way in
  shared.toml(kHead + "[packages]\nx = { path = \"real\" }\n");
  CHECK(shared.write("linked/write.psf").status == 403);
  CHECK(shared.live("join", "linked/live.psf").status == 403);
  CHECK_FALSE(fs::exists(shared.hub / "real" / "write.psf"));
}

TEST_CASE(
    "the shared listing knows the built-in Scratchpad: its flows carry no warning, a missing station still does") {
  SharedHub shared;
  const auto header = [](const std::string& station) {
    return std::string(R"({"paperboat":1,"station":)") + station + R"(,"flow":{"nodes":[],"edges":[]}})";
  };
  shared.flow("flows/sketch.psf", header(R"({"name":"scratchpad"})"));
  shared.flow("flows/versioned.psf", header(R"({"name":"scratchpad","version":"0.3.0"})"));
  shared.flow("flows/nameless.psf", header(R"({"name":""})"));  // a pre-fix shared session's: the Scratchpad's too
  shared.flow("flows/lost.psf", header(R"({"name":"pendulum","version":"0.2.0"})"));
  const auto listing = ask(shared.port, "GET", "/__paperboat/hub/files?hub=lab");
  REQUIRE(listing.status == 200);
  const json rows = json::parse(listing.body);
  const auto row = [&](const std::string& path) {
    const auto at = std::ranges::find_if(rows, [&](const json& r) { return r.value("path", "") == path; });
    REQUIRE(at != rows.end());
    return *at;
  };
  for (const char* path : {"flows/sketch.psf", "flows/versioned.psf", "flows/nameless.psf"}) {
    INFO(path);
    CHECK_FALSE(row(path).contains("warn"));
    CHECK(row(path).contains("station"));
    CHECK(row(path).contains("mtime"));
  }
  CHECK(row("flows/sketch.psf")["station"]["name"] == "scratchpad");
  CHECK(row("flows/lost.psf").value("warn", "") == "pendulum 0.2.0 not found");
}

#endif
