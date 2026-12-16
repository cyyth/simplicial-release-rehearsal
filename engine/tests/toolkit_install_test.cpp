// Installer coverage for toolkit installation, across every entry in the toolkit registry (paperboat's toolkits.toml).
//
// Installing a toolkit is the one path that clones or copies into the tree, writes a marker,
// keeps a backup, and then rebuilds the host; it runs once per toolkit and, when it fails,
// only for a user. Fixtures here are local folders, so the whole lifecycle runs with no git
// remote, no network, and no dependency on the real checkout.

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <mutex>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <vector>

#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>

#include <catch2/catch_test_macros.hpp>

#include <csignal>

#include "paperboat/core/process.hpp"
#include <nlohmann/json.hpp>

#include "paperboat/toolkit/installer.hpp"
#include "paperboat/toolkit/platform.hpp"

namespace fs = std::filesystem;
using paperboat::toolkit::HostBuild;
using paperboat::toolkit::ToolkitEntry;
using paperboat::toolkit::install_toolkit;
using paperboat::toolkit::list_toolkit_versions;
using paperboat::toolkit::list_toolkits;
using paperboat::toolkit::load_toolkits_manifest;
using paperboat::toolkit::toolkit_registry;
using paperboat::toolkit::uninstall_toolkit;

namespace {

// tests/ is <repo>/engine/tests, and PAPERBOAT_TEST_DATA is <repo>/engine/tests/data.
const fs::path kRepoRoot = fs::path(PAPERBOAT_TEST_DATA).parent_path().parent_path().parent_path();

void write_file(const fs::path& path, std::string_view text) {
  fs::create_directories(path.parent_path());
  std::ofstream out(path);
  out << text;
  REQUIRE(out.good());
}

// The registry the tests use: $PAPERBOAT_DATA_DIR (CI checks out paperboat's), a paperboat checkout beside this one,
// or the installed paperboat's.
std::vector<ToolkitEntry> registry() {
  const fs::path path = toolkit_registry(kRepoRoot);
  INFO("no toolkit registry: set PAPERBOAT_DATA_DIR to a paperboat checkout, or install paperboat");
  REQUIRE_FALSE(path.empty());
  return load_toolkits_manifest(path);
}

// A fixture's registry for one test: $PAPERBOAT_DATA_DIR at `dir`, put back after.
struct DataDir {
  std::string old;
  bool had;
  explicit DataDir(const fs::path& dir) {
    const char* v = std::getenv("PAPERBOAT_DATA_DIR");
    had = v != nullptr;
    if (had) old = v;
    setenv("PAPERBOAT_DATA_DIR", dir.c_str(), 1);
  }
  ~DataDir() { had ? setenv("PAPERBOAT_DATA_DIR", old.c_str(), 1) : unsetenv("PAPERBOAT_DATA_DIR"); }
};

std::string read_file(const fs::path& path) {
  std::ifstream in(path);
  return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

// The shape the real optional packages have: a catalog entry that names a source, and a folder
// with a register list, one folder per block, and its examples.
struct Fixture {
  fs::path root;     // the repository the installer writes into
  fs::path station;  // the station asking for the toolkit
  fs::path source;   // the local toolkit folder the catalog points at
  fs::path target;   // root/engine/toolkit/<name>, where the install lands
};

Fixture make_fixture(const fs::path& tmp, const ToolkitEntry& entry) {
  Fixture f;
  f.root = tmp / ("repo-" + entry.name);
  f.station = tmp / ("station-" + entry.name);
  f.source = tmp / ("source-" + entry.name);
  f.target = f.root / "engine" / "toolkit" / entry.name;

  std::ostringstream manifest;
  manifest << "[[toolkits]]\nname = \"" << entry.name << "\"\nkind = \"optional\"\nrepo = \""
           << f.source.generic_string() << "\"\ndescription = \"" << entry.description << "\"\n";
  manifest << "blocks = [";
  for (std::size_t i = 0; i < entry.blocks.size(); ++i) {
    manifest << (i ? ", " : "") << "\"" << entry.blocks[i] << "\"";
  }
  manifest << "]\n";
  write_file(f.root / "toolkits.toml", manifest.str());

  // The station requires the toolkit: list_toolkits reports `required` from this file.
  write_file(f.station / "toolkit_requirements.toml", "toolkits = [\"" + entry.name + "\"]\n");

  write_file(f.source / "toolkit.toml",
             "name = \"" + entry.name + "\"\noptional = true\nregister = [\"register_" + entry.name + "\"]\n");
  // A real package is a CMake project the host adds as a subdirectory after install.
  write_file(f.source / "CMakeLists.txt", "add_library(paperboat_fixture_" + entry.name + " INTERFACE)\n");
  for (const auto& block : entry.blocks) {
    write_file(f.source / "src" / entry.name / block / (block + ".cpp"), "// fixture block\n");
  }
  write_file(f.source / "examples" / "demo" / "descriptor.toml", "domain = \"" + entry.name + "\"\n");
  return f;
}

// A host project like the engine: it fails unless the toolkit is installed and can be added.
// `builds` false makes configure succeed but the build step fail, as a broken host would.
std::string host_cmake(const Fixture& fixture, bool builds) {
  std::ostringstream out;
  out << "cmake_minimum_required(VERSION 3.20)\nproject(paperboat_host_check LANGUAGES NONE)\n"
      << "if(NOT EXISTS \"" << (fixture.target / "toolkit.toml").generic_string() << "\")\n"
      << "  message(FATAL_ERROR \"the toolkit is not installed\")\n"
      << "endif()\n";
  if (builds) {
    out << "add_subdirectory(\"" << fixture.target.generic_string() << "\" \"${CMAKE_BINARY_DIR}/toolkit\")\n"
        << "add_custom_target(host_check ALL COMMAND ${CMAKE_COMMAND} -E echo \"host built\")\n";
  } else {
    out << "add_custom_target(host_check ALL\n"
        << "  COMMAND ${CMAKE_COMMAND} -E cat \"${CMAKE_CURRENT_SOURCE_DIR}/missing.txt\")\n";
  }
  return out.str();
}

HostBuild no_rebuild() {
  HostBuild host;
  host.skip_rebuild = true;
  return host;
}

}  // namespace

TEST_CASE("every toolkit in the registry installs, lists and uninstalls") {
  const auto catalog = registry();
  REQUIRE_FALSE(catalog.empty());

  const fs::path tmp = fs::temp_directory_path() / "paperboat_toolkit_matrix";
  std::error_code ec;
  fs::remove_all(tmp, ec);

  for (const auto& entry : catalog) {
    DYNAMIC_SECTION("toolkit " << entry.name) {
      REQUIRE_FALSE(entry.blocks.empty());
      const Fixture fixture = make_fixture(tmp, entry);
      const DataDir data(fixture.root);

      std::vector<std::string> log;
      const auto logger = [&](std::string_view level, std::string_view text) {
        log.emplace_back(std::string(level) + ": " + std::string(text));
      };

      // Every toolkit's install must leave the host buildable with that package added.
      const fs::path host_src = tmp / ("host-" + entry.name);
      const fs::path host_build = tmp / ("host-build-" + entry.name);
      write_file(host_src / "CMakeLists.txt", host_cmake(fixture, true));
      HostBuild host;
      host.source_dir = host_src;
      host.build_dir = host_build;

      const auto installed = install_toolkit(entry.name, "local", fixture.root, host, logger);
      CAPTURE(installed.message);
      CHECK(installed.ok);
      CHECK(fs::is_regular_file(host_build / "CMakeCache.txt"));
      CHECK(fs::is_regular_file(fixture.target / "toolkit.toml"));
      for (const auto& block : entry.blocks) {
        CHECK(fs::is_regular_file(fixture.target / "src" / entry.name / block / (block + ".cpp")));
      }
      CHECK(fs::is_directory(fixture.target / "examples"));
      CHECK_FALSE(log.empty());

      // The marker records the source; list_toolkits reports it installed and required.
      const fs::path marker = fixture.target / ".paperboat-toolkit.json";
      REQUIRE(fs::is_regular_file(marker));
      const auto record = nlohmann::json::parse(read_file(marker));
      CHECK(record["version"] == "local");
      CHECK(record["ref"] == "local");
      CHECK(record["commit"] == "local");

      const auto list = list_toolkits(fixture.root, fixture.station);
      REQUIRE(list.size() == 2);
      CHECK(list[0].builtin);
      CHECK(list[0].installed);  // the built-in entry is always installed
      CHECK(list[1].name == entry.name);
      CHECK(list[1].installed);
      CHECK(list[1].required);
      CHECK(list[1].version == "local");
      CHECK(list[1].blocks == entry.blocks);

      // Installing over an install (the version-switch path) rebuilds again and replaces the tree.
      const auto again = install_toolkit(entry.name, "local", fixture.root, host, logger);
      CAPTURE(again.message);
      CHECK(again.ok);
      CHECK(fs::is_regular_file(fixture.target / "toolkit.toml"));
      CHECK(fs::is_regular_file(marker));

      const auto removed = uninstall_toolkit(entry.name, fixture.root, no_rebuild(), logger);
      CAPTURE(removed.message);
      CHECK(removed.ok);
      CHECK_FALSE(fs::exists(fixture.target));
      CHECK_FALSE(list_toolkits(fixture.root, fixture.station)[1].installed);
    }
  }
  fs::remove_all(tmp, ec);
}

TEST_CASE("a toolkit installs what it requires first, and cannot be uninstalled before it") {
  const fs::path tmp = fs::temp_directory_path() / "paperboat_toolkit_needs";
  std::error_code ec;
  fs::remove_all(tmp, ec);
  const fs::path root = tmp / "repo";

  for (const std::string name : {"lib", "app"}) {
    const fs::path source = tmp / ("source-" + name);
    write_file(source / "toolkit.toml",
               "name = \"" + name + "\"\noptional = true\nregister = [\"register_" + name + "\"]\n");
    write_file(source / "CMakeLists.txt", "add_library(paperboat_fixture_" + name + " INTERFACE)\n");
  }
  // `app` links `lib`, as the control toolkit links the optimization one: one press installs both.
  write_file(root / "toolkits.toml", "[[toolkits]]\nname = \"lib\"\nkind = \"optional\"\nrepo = \"" +
                                         (tmp / "source-lib").generic_string() +
                                         "\"\n"
                                         "[[toolkits]]\nname = \"app\"\nkind = \"optional\"\nrepo = \"" +
                                         (tmp / "source-app").generic_string() + "\"\nneeds = [\"lib\"]\n");
  const DataDir data(root);

  std::vector<std::string> log;
  const auto logger = [&](std::string_view level, std::string_view text) {
    log.emplace_back(std::string(level) + ": " + std::string(text));
  };

  const auto installed = install_toolkit("app", "local", root, no_rebuild(), logger);
  CAPTURE(installed.message);
  CHECK(installed.ok);
  CHECK(fs::is_regular_file(root / "engine" / "toolkit" / "lib" / "toolkit.toml"));
  CHECK(fs::is_regular_file(root / "engine" / "toolkit" / "app" / "toolkit.toml"));
  const auto lib_at =
      std::ranges::find_if(log, [](const std::string& line) { return line.find("\"lib\"") != std::string::npos; });
  const auto app_at =
      std::ranges::find_if(log, [](const std::string& line) { return line.find("\"app\"") != std::string::npos; });
  CHECK(lib_at < app_at);  // the requirement is on disk before the toolkit that links it
  CHECK(installed.message.find("lib, app") != std::string::npos);

  // Removing the requirement first would break the next build: name what needs it.
  const auto blocked = uninstall_toolkit("lib", root, no_rebuild(), logger);
  CAPTURE(blocked.message);
  CHECK_FALSE(blocked.ok);
  CHECK(blocked.message.find("required by \"app\"") != std::string::npos);
  CHECK(fs::is_regular_file(root / "engine" / "toolkit" / "lib" / "toolkit.toml"));

  CHECK(uninstall_toolkit("app", root, no_rebuild(), logger).ok);
  const auto removed = uninstall_toolkit("lib", root, no_rebuild(), logger);
  CAPTURE(removed.message);
  CHECK(removed.ok);
  fs::remove_all(tmp, ec);
}

TEST_CASE("a toolkit's links never carry what they point at outside it (paperboat#269 review)") {
  const fs::path tmp = fs::temp_directory_path() / "paperboat_toolkit_links";
  std::error_code ec;
  fs::remove_all(tmp, ec);
  const fs::path root = tmp / "repo", secret = tmp / "home" / ".ssh" / "id_ed25519";
  write_file(secret, "not a real key\n");
  std::vector<std::string> log;
  const auto logger = [&](std::string_view level, std::string_view text) {
    log.emplace_back(std::string(level) + ": " + std::string(text));
  };
  // one toolkit per way out: an absolute link, a relative one, a linked folder; and one whose link stays inside
  const std::vector<std::pair<std::string, fs::path>> cases = {
      {"absolute", secret},
      {"relative", fs::path("..") / "home" / ".ssh" / "id_ed25519"},
      {"folder", secret.parent_path()},
      {"inner", "toolkit.toml"}};
  std::string registry;
  for (const auto& [name, target] : cases) {
    const fs::path source = tmp / ("source-" + name);
    write_file(source / "toolkit.toml", "name = \"" + name + "\"\noptional = true\n");
    write_file(source / "CMakeLists.txt", "add_library(paperboat_fixture_" + name + " INTERFACE)\n");
    fs::create_symlink(target, source / "key");
    registry +=
        "[[toolkits]]\nname = \"" + name + "\"\nkind = \"optional\"\nrepo = \"" + source.generic_string() + "\"\n";
  }
  write_file(root / "toolkits.toml", registry);
  const DataDir data(root);
  for (const auto& [name, target] : cases) {
    INFO(name);
    const auto r = install_toolkit(name, "local", root, no_rebuild(), logger);
    const fs::path installed = root / "engine" / "toolkit" / name;
    if (name == "inner") {
      CAPTURE(r.message);
      CHECK(r.ok);
      CHECK(fs::is_symlink(installed / "key"));  // kept a link, inside
      continue;
    }
    CHECK_FALSE(r.ok);
    CHECK(r.message.find("links outside") != std::string::npos);
    CHECK_FALSE(fs::exists(installed));
    // nothing anywhere under the root holds the key's bytes
    for (fs::recursive_directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec))
      if (it->is_regular_file() && !it->is_symlink()) {
        std::ifstream in(it->path());
        const std::string body((std::istreambuf_iterator<char>(in)), {});
        CHECK(body.find("not a real key") == std::string::npos);
      }
  }
  fs::remove_all(tmp, ec);
}

TEST_CASE("an update refused for a link out leaves the installed toolkit as it was (simplicial#246 review)") {
  const fs::path tmp = fs::temp_directory_path() / "paperboat_toolkit_link_update";
  std::error_code ec;
  fs::remove_all(tmp, ec);
  const fs::path root = tmp / "repo", source = tmp / "source-upd", secret = tmp / "home" / ".ssh" / "id_ed25519";
  write_file(secret, "not a real key\n");
  write_file(source / "toolkit.toml", "name = \"upd\"\noptional = true\n");
  write_file(source / "CMakeLists.txt", "add_library(paperboat_fixture_upd INTERFACE)\n");
  write_file(source / "first.txt", "the installed version\n");
  write_file(root / "toolkits.toml",
             "[[toolkits]]\nname = \"upd\"\nkind = \"optional\"\nrepo = \"" + source.generic_string() + "\"\n");
  const DataDir data(root);
  const auto logger = [](std::string_view, std::string_view) {};
  const fs::path installed = root / "engine" / "toolkit" / "upd";
  REQUIRE(install_toolkit("upd", "local", root, no_rebuild(), logger).ok);
  REQUIRE(fs::is_regular_file(installed / "first.txt"));

  // the next version of the source links out: the update is refused, and what was installed stays
  fs::create_symlink(secret, source / "key");
  write_file(source / "first.txt", "the refused version\n");
  const auto r = install_toolkit("upd", "local", root, no_rebuild(), logger);
  CHECK_FALSE(r.ok);
  CHECK(r.message.find("links outside") != std::string::npos);
  REQUIRE(fs::is_regular_file(installed / "toolkit.toml"));
  std::ifstream in(installed / "first.txt");
  const std::string body((std::istreambuf_iterator<char>(in)), {});
  CHECK(body == "the installed version\n");
  CHECK_FALSE(fs::exists(installed / "key"));
  CHECK(uninstall_toolkit("upd", root, no_rebuild(), logger).ok);  // and it still uninstalls as an installed toolkit
  fs::remove_all(tmp, ec);
}

TEST_CASE("the cmake a build was made with is taken from its cache, not from PATH") {
  const fs::path tmp = fs::temp_directory_path() / "paperboat_cmake_cache";
  std::error_code ec;
  fs::remove_all(tmp, ec);
  const fs::path fake_cmake = tmp / "bin" / "cmake.exe";
  write_file(fake_cmake, "// a cmake stand-in\n");
  write_file(tmp / "build" / "CMakeCache.txt", "# This is the CMakeCache file.\nCMAKE_COMMAND:INTERNAL=" +
                                                   fake_cmake.generic_string() + "\nCMAKE_GENERATOR:INTERNAL=Ninja\n");
  CHECK(paperboat::platform::cmake_command(tmp / "build") == fake_cmake.generic_string());
  // The cache above it is found too: a station's own build folder often has none of its own.
  CHECK(paperboat::platform::cmake_command(tmp / "build" / "Release") == fake_cmake.generic_string());
  // Nothing recorded anywhere: whatever cmake the program itself was built with, or PATH's.
  CHECK_FALSE(paperboat::platform::cmake_command(tmp / "elsewhere").empty());
  fs::remove_all(tmp, ec);
}

TEST_CASE("installing a toolkit rebuilds the host, and a broken host build fails the install") {
  const auto catalog = registry();
  REQUIRE_FALSE(catalog.empty());
  const ToolkitEntry& entry = catalog.front();

  const fs::path tmp = fs::temp_directory_path() / "paperboat_toolkit_rebuild";
  std::error_code ec;
  fs::remove_all(tmp, ec);

  const Fixture fixture = make_fixture(tmp, entry);
  const DataDir data(fixture.root);
  const fs::path toolkit_file = fixture.target / "toolkit.toml";
  const fs::path host_src = tmp / "host-src";
  const fs::path host_build = tmp / "host-build";

  HostBuild host;
  host.source_dir = host_src;
  host.build_dir = host_build;
  std::vector<std::string> log;
  const auto logger = [&](std::string_view level, std::string_view text) {
    log.emplace_back(std::string(level) + ": " + std::string(text));
  };

  write_file(host_src / "CMakeLists.txt", host_cmake(fixture, true));
  const auto installed = install_toolkit(entry.name, "local", fixture.root, host, logger);
  CAPTURE(installed.message);
  CHECK(installed.ok);
  CHECK(fs::is_regular_file(host_build / "CMakeCache.txt"));
  CHECK(fs::is_regular_file(toolkit_file));

  // A host that no longer builds fails the install with the rebuild's own message, but leaves
  // the toolkit in place: the user can fix the build and install again.
  write_file(host_src / "CMakeLists.txt", host_cmake(fixture, false));
  const auto broken = install_toolkit(entry.name, "local", fixture.root, host, logger);
  CAPTURE(broken.message);
  CHECK_FALSE(broken.ok);
  CHECK(broken.message.find("rebuild failed") != std::string::npos);
  CHECK(broken.message.find("cmake build failed") != std::string::npos);
  CHECK(fs::is_regular_file(toolkit_file));
  // Its files are there but it did not build: it lists as not installed, so it is offered again.
  CHECK_FALSE(list_toolkits(fixture.root, fixture.station)[1].installed);

  // Once fixed, the next install rebuilds and succeeds.
  write_file(host_src / "CMakeLists.txt", host_cmake(fixture, true));
  const auto recovered = install_toolkit(entry.name, "local", fixture.root, host, logger);
  CAPTURE(recovered.message);
  CHECK(recovered.ok);
  CHECK(list_toolkits(fixture.root, fixture.station)[1].installed);

  fs::remove_all(tmp, ec);
}

TEST_CASE(
    "the registry beside the paperboat on PATH: an absolute entry's executable, never `.` or a plain file (#132)") {
  const fs::path tmp = fs::temp_directory_path() / "paperboat_registry_on_path";
  std::error_code ec;
  fs::remove_all(tmp, ec);
  const auto command = [&](const fs::path& dir, bool executable) {
    write_file(dir / "paperboat", "#!/bin/sh\n");
    if (executable) fs::permissions(dir / "paperboat", fs::perms::owner_all, fs::perm_options::replace);
    write_file(dir / "toolkits.toml", "toolkits = []\n");  // a build folder's layout: the registry beside it
  };
  command(tmp / "dot", true);
  command(tmp / "plain", false);
  command(tmp / "prefix" / "bin", false);
  fs::permissions(tmp / "prefix" / "bin" / "paperboat", fs::perms::owner_all, fs::perm_options::replace);
  fs::remove(tmp / "prefix" / "bin" / "toolkits.toml");
  write_file(tmp / "prefix" / "share" / "paperboat" / "toolkits.toml", "toolkits = []\n");

  std::map<std::string, std::optional<std::string>> saved;
  for (const char* v : {"PAPERBOAT_DATA_DIR", "PAPERBOAT_BIN", "PATH"}) {
    const char* old = std::getenv(v);
    saved[v] = old ? std::optional<std::string>(old) : std::nullopt;
    unsetenv(v);
  }
  const fs::path cwd = fs::current_path();
  fs::current_path(tmp / "dot");
  setenv("PATH", (".:" + (tmp / "plain").string() + ":" + (tmp / "prefix" / "bin").string()).c_str(), 1);
  const fs::path found = toolkit_registry(tmp / "root");  // no paperboat checkout beside this root
  fs::current_path(cwd);
  for (const auto& [v, old] : saved) old ? setenv(v.c_str(), old->c_str(), 1) : unsetenv(v.c_str());
  CHECK(found == fs::weakly_canonical(tmp / "prefix" / "share" / "paperboat" / "toolkits.toml"));
  fs::remove_all(tmp, ec);
}

TEST_CASE("the toolkits paperboat lists from its index, else toolkits.toml for an older paperboat (pb#256)") {
  const fs::path tmp = fs::temp_directory_path() / "paperboat_registry_from_cli";
  std::error_code ec;
  fs::remove_all(tmp, ec);
  // a stand-in paperboat: `toolkit list --json` runs `body` (a warning on stderr too, as an index's may), in a build
  // folder's layout with a toolkits.toml beside it
  const auto stand_in = [&](const std::string& name, const std::string& body) {
    const fs::path dir = tmp / name;
    write_file(
        dir / "paperboat",
        "#!/bin/sh\n[ \"$1 $2 $3\" = \"toolkit list --json\" ] || exit 2\necho 'paperboat: index x: a warning' >&2\n" +
            body + "\n");
    fs::permissions(dir / "paperboat", fs::perms::owner_all, fs::perm_options::replace);
    write_file(dir / "toolkits.toml", "[[toolkits]]\nname = \"fromfile\"\nkind = \"optional\"\nrepo = \"r\"\n");
    setenv("PAPERBOAT_BIN", (dir / "paperboat").c_str(), 1);
  };
  const auto prints = [](const std::string& list) { return "cat <<'EOF'\n" + list + "\nEOF"; };
  std::map<std::string, std::optional<std::string>> saved;
  for (const char* v : {"PAPERBOAT_DATA_DIR", "PAPERBOAT_BIN", "PATH"}) {
    const char* old = std::getenv(v);
    saved[v] = old ? std::optional<std::string>(old) : std::nullopt;
  }
  unsetenv("PAPERBOAT_DATA_DIR");
  setenv("PATH", "/usr/bin:/bin", 1);
  const fs::path root = tmp / "root";
  const auto names = [&] {
    std::vector<std::string> out;
    for (const auto& e : list_toolkits(root))
      if (!e.builtin) out.push_back(e.name);
    return out;
  };

  stand_in("new",
           prints(R"([{"name":"base","kind":"base","repo":"b","description":"","needs":[],"blocks":[],"commits":{}},
    {"name":"control","kind":"optional","repo":"https://example.org/control.git","description":"Control","needs":["optimization"],
     "blocks":["pid","lqr"],"commits":{"v1.0.0":"1111111111111111111111111111111111111111"},"installed":false,"extra":{"a":[1,2,3]}},
    {"name":"../../evil","kind":"optional","repo":"r","commits":{}}])"));
  const auto list = list_toolkits(root);
  const auto control = std::ranges::find_if(list, [](const ToolkitEntry& e) { return e.name == "control"; });
  REQUIRE(control != list.end());
  CHECK(control->needs == std::vector<std::string>{"optimization"});
  CHECK(control->blocks == std::vector<std::string>{"pid", "lqr"});
  CHECK(control->commits.at("v1.0.0") == std::string(40, '1'));
  CHECK(control->repo == "https://example.org/control.git");
  CHECK(names() == std::vector<std::string>{"control"});  // base is the built-in entry; a name that isn't one, skipped

  // an older paperboat (no pins in its list), one that fails, or a reply past 8 MB: the toolkits.toml beside it
  stand_in("old", prints(R"([{"name":"control","kind":"optional","repo":"r","description":"","installed":false}])"));
  CHECK(names() == std::vector<std::string>{"fromfile"});
  stand_in("broken", prints("not json"));
  CHECK(names() == std::vector<std::string>{"fromfile"});
  stand_in(
      "huge",
      "printf '[{\"name\":\"control\",\"commits\":{},\"description\":\"'; head -c 9000000 /dev/zero | tr '\\0' x; printf '\"}]'");
  CHECK(names() == std::vector<std::string>{"fromfile"});

  // a command (this process, not a server) waits for paperboat: a working one's answer is used at once, a hung one's
  // after 10 s at most, its process killed
  stand_in("hung", "sleep 61; " + prints("[]"));
  auto t0 = std::chrono::steady_clock::now();
  CHECK(names() == std::vector<std::string>{"fromfile"});
  CHECK(std::chrono::steady_clock::now() - t0 < std::chrono::seconds(12));
  CHECK(std::chrono::steady_clock::now() - t0 >= std::chrono::seconds(9));
  CHECK(std::system("for i in $(seq 20); do pgrep -f '[s]leep 61' > /dev/null || exit 0; sleep 0.1; done; exit 1") ==
        0);  // killed, its process group with it

  // a long-lived server never waits: the last answer (or toolkits.toml) meanwhile, the new one on a thread; an install
  // still waits, 10 s at most
  paperboat::toolkit::paperboat_in_background(true);
  stand_in("hung2", "sleep 62; " + prints("[]"));
  t0 = std::chrono::steady_clock::now();
  CHECK(names() == std::vector<std::string>{"fromfile"});
  CHECK(std::chrono::steady_clock::now() - t0 < std::chrono::seconds(2));
  list_toolkit_versions("none", root);
  CHECK(std::chrono::steady_clock::now() - t0 < std::chrono::seconds(12));
  stand_in("new3", prints(R"([{"name":"control","kind":"optional","repo":"r","commits":{}}])"));
  CHECK(names() == std::vector<std::string>{"fromfile"});  // asked now, on its thread
  for (int i = 0; i < 100 && names() != std::vector<std::string>{"control"}; ++i)
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
  CHECK(names() == std::vector<std::string>{"control"});
  paperboat::toolkit::paperboat_in_background(false);

  // $PAPERBOAT_DATA_DIR names the registry outright (a fixture, CI's checkout): paperboat isn't asked
  stand_in("new2", prints(R"([{"name":"control","kind":"optional","repo":"r","commits":{}}])"));
  write_file(tmp / "data" / "toolkits.toml", "[[toolkits]]\nname = \"fromdata\"\nkind = \"optional\"\nrepo = \"r\"\n");
  setenv("PAPERBOAT_DATA_DIR", (tmp / "data").c_str(), 1);
  CHECK(names() == std::vector<std::string>{"fromdata"});
  // nor a toolkits.toml name that isn't one
  write_file(tmp / "data" / "toolkits.toml",
             "[[toolkits]]\nname = \"../../evil\"\nkind = \"optional\"\nrepo = \"r\"\n");
  CHECK_THROWS(load_toolkits_manifest(tmp / "data" / "toolkits.toml"));

  for (const auto& [v, old] : saved) old ? setenv(v.c_str(), old->c_str(), 1) : unsetenv(v.c_str());
  fs::remove_all(tmp, ec);
}

TEST_CASE(
    "SIGTERM sent across paperboat's start, over and over: each one reaches the process's own handler, none left running (pb#256)") {
  const fs::path tmp = fs::temp_directory_path() / "paperboat_signal_probe";
  std::error_code ec;
  fs::remove_all(tmp, ec);
  fs::create_directories(tmp / "pids");
  // a paperboat that answers at once, and says it ran
  write_file(tmp / "paperboat", "#!/bin/sh\necho $$ > " + (tmp / "pids").string() +
                                    "/$$\n"
                                    "echo '[{\"name\":\"k\",\"kind\":\"optional\",\"repo\":\"r\",\"commits\":{}}]'\n");
  fs::permissions(tmp / "paperboat", fs::perms::owner_all, fs::perm_options::replace);
  const auto r = paperboat::core::ProcessRunner::run_sync(
      {PAPERBOAT_TEST_SIGNAL_PROBE, (tmp / "paperboat").string(), tmp.string(), "300"}, {}, {},
      std::chrono::seconds(120));
  INFO("sent, lost: " << r.stdout_text << r.stderr_text);
  CHECK(r.exit_code == 0);
  int sent = 0;
  std::istringstream(r.stdout_text) >> sent;
  CHECK(sent > 50);
  int left = 0;
  for (const auto& f : fs::directory_iterator(tmp / "pids")) {
    const int pid = std::stoi(f.path().filename().string());
    bool gone = false;
    for (int i = 0; i < 20 && !gone; ++i, std::this_thread::sleep_for(std::chrono::milliseconds(50)))
      gone = ::kill(pid, 0) != 0;
    left += gone ? 0 : 1;
  }
  CHECK(left == 0);
  fs::remove_all(tmp, ec);
}

// Environment variables set for one test, put back after.
struct Env {
  std::vector<std::pair<std::string, std::optional<std::string>>> saved;
  void set(const char* name, const std::optional<std::string>& value) {
    const char* v = std::getenv(name);
    saved.emplace_back(name, v ? std::optional<std::string>(v) : std::nullopt);
    value ? setenv(name, value->c_str(), 1) : unsetenv(name);
  }
  ~Env() {
    for (auto it = saved.rbegin(); it != saved.rend(); ++it)
      it->second ? setenv(it->first.c_str(), it->second->c_str(), 1) : unsetenv(it->first.c_str());
  }
};

TEST_CASE(
    "an installed Simplicial without CMake or a C++ compiler says so before it installs anything (paperboat#444)") {
  // An app's release folder (an SDK, no engine sources) builds an optional toolkit as a native plugin with the host's
  // CMake: the scratchpad and Python and Julia stations load it. A C++ station gets the toolkit from Paperboat's build
  // image instead (paperboat#392). Missing tools are named up front, not "sh: cmake: command not found" from a
  // half-done install that leaves the toolkit listed as installed.
  const fs::path tmp = fs::temp_directory_path() / "paperboat_toolkit_no_cmake";
  std::error_code ec;
  fs::remove_all(tmp, ec);
  const fs::path release = tmp / "simplicial";
  write_file(release / "lib" / "cmake" / "Paperboat" / "PaperboatConfig.cmake", "# an installed SDK\n");
  const fs::path source = tmp / "source-solo";
  write_file(source / "toolkit.toml", "name = \"solo\"\noptional = true\nregister = [\"register_solo\"]\n");
  write_file(source / "CMakeLists.txt", "add_library(paperboat_fixture_solo INTERFACE)\n");
  write_file(release / "toolkits.toml",
             "[[toolkits]]\nname = \"solo\"\nkind = \"optional\"\nrepo = \"" + source.generic_string() + "\"\n");
  const DataDir data(release);
  const fs::path bin = tmp / "bin";
  fs::create_directories(bin);
  const auto tool = [&](const char* name) {
    write_file(bin / name, "#!/bin/sh\nexit 0\n");
    fs::permissions(bin / name, fs::perms::owner_all, fs::perm_options::add);
  };
  Env env;
  env.set("PAPERBOAT_HOME", (tmp / "home").string());
  env.set("PATH", bin.string());
  env.set("CXX", std::nullopt);
  REQUIRE(paperboat::toolkit::toolkits_dir(release) == tmp / "home" / "toolkits");

  // The tools, asked as the install asks: CMake by the command a plugin build would run, a compiler on PATH or $CXX.
  // (The install itself finds this test's own build's cmake through its CMakeCache, beside the test binary, so a
  // missing CMake is checked here, and the install with a missing compiler below.)
  CHECK(paperboat::toolkit::plugin_build_tools_missing("cmake") ==
        "CMake (cmake) and a C++ compiler (c++, g++ or clang++)");
  CHECK(paperboat::toolkit::plugin_build_tools_missing((tmp / "gone" / "cmake").string())
            .starts_with("CMake (cmake) and"));
  tool("cmake");
  CHECK(paperboat::toolkit::plugin_build_tools_missing("cmake") == "a C++ compiler (c++, g++ or clang++)");
  CHECK(paperboat::toolkit::plugin_build_tools_missing((bin / "cmake").string()) ==
        "a C++ compiler (c++, g++ or clang++)");
  tool("my-cxx");
  env.set("CXX", "my-cxx -std=c++20");
  CHECK(paperboat::toolkit::plugin_build_tools_missing("cmake").empty());
  fs::remove(bin / "cmake");
  CHECK(paperboat::toolkit::plugin_build_tools_missing("cmake") == "CMake (cmake)");
  env.set("CXX", "no-such-cxx");
  CHECK(paperboat::toolkit::plugin_build_tools_missing((bin / "my-cxx").string()) ==
        "a C++ compiler (CXX is no-such-cxx)");

  // The install with no compiler: it stops before writing anything, naming it and who doesn't need it
  env.set("CXX", std::nullopt);
  fs::remove(bin / "my-cxx");
  const auto r = install_toolkit("solo", "local", release, HostBuild{}, {});
  CAPTURE(r.message);
  CHECK_FALSE(r.ok);
  CHECK(r.message.find("a C++ compiler (c++, g++ or clang++)") != std::string::npos);
  CHECK(r.message.find("install the toolkit again") != std::string::npos);
  CHECK(r.message.find("C++ station") != std::string::npos);
  CHECK(r.message.find("command not found") == std::string::npos);
  CHECK(r.message.find("Install it: " + paperboat::toolkit::plugin_build_tools_command(false, true)) !=
        std::string::npos);
  // nothing was written: the toolkit is not listed as installed
  CHECK_FALSE(fs::exists(tmp / "home" / "toolkits" / "solo"));
  const auto list = list_toolkits(release, {});
  const auto solo = std::ranges::find_if(list, [](const auto& t) { return t.name == "solo"; });
  REQUIRE(solo != list.end());
  CHECK_FALSE(solo->installed);
  fs::remove_all(tmp, ec);
}

TEST_CASE(
    "a toolkit's plugin is configured asking for the toolkit, so a retry after its dependency is installed builds (#362)") {
  // `option(PAPERBOAT_WITH_OPENCV ... ${OpenCV_FOUND})` keeps its first answer in the build folder's cache: configured
  // without OpenCV it stayed OFF, and the install failed the same way after OpenCV was installed. Each configure now
  // asks for the toolkit and what it requires, whatever the cache answered.
  CHECK(paperboat::toolkit::plugin_configure_flags({"opencv"}) ==
        std::vector<std::string>{"-DPAPERBOAT_WITH_OPENCV=ON"});
  CHECK(paperboat::toolkit::plugin_configure_flags({"optimization", "control", "solo-cv"}) ==
        std::vector<std::string>{"-DPAPERBOAT_WITH_OPTIMIZATION=ON", "-DPAPERBOAT_WITH_CONTROL=ON",
                                 "-DPAPERBOAT_WITH_SOLO_CV=ON"});
  CHECK(paperboat::toolkit::plugin_configure_flags({}).empty());
}

TEST_CASE("installs run one at a time: a second waits for the first (#178)") {
  const fs::path tmp = fs::temp_directory_path() / "paperboat_toolkit_one_at_a_time";
  std::error_code ec;
  fs::remove_all(tmp, ec);
  const fs::path root = tmp / "repo";
  const fs::path source = tmp / "source-solo";
  write_file(source / "toolkit.toml", "name = \"solo\"\noptional = true\nregister = [\"register_solo\"]\n");
  write_file(source / "CMakeLists.txt", "add_library(paperboat_fixture_solo INTERFACE)\n");
  write_file(root / "toolkits.toml",
             "[[toolkits]]\nname = \"solo\"\nkind = \"optional\"\nrepo = \"" + source.generic_string() + "\"\n");
  const DataDir data(root);

  // the first install holds in its log until it is let go; the second, in another thread meanwhile, must not start
  std::mutex mutex;
  std::condition_variable changed;
  bool first_in = false, release = false, second_started = false;
  std::thread first([&] {
    const auto r = install_toolkit("solo", "local", root, no_rebuild(), [&](std::string_view, std::string_view text) {
      if (!text.starts_with("installing toolkit")) return;
      std::unique_lock lock(mutex);
      first_in = true;
      changed.notify_all();
      changed.wait(lock, [&] { return release; });
    });
    CHECK(r.ok);
  });
  {
    std::unique_lock lock(mutex);
    changed.wait(lock, [&] { return first_in; });
  }
  std::thread second([&] {
    const auto r = install_toolkit("solo", "local", root, no_rebuild(), [&](std::string_view, std::string_view text) {
      if (!text.starts_with("installing toolkit")) return;
      std::lock_guard lock(mutex);
      second_started = true;
    });
    CHECK(r.ok);
  });
  std::this_thread::sleep_for(std::chrono::milliseconds(300));
  {
    std::lock_guard lock(mutex);
    CHECK_FALSE(second_started);
    release = true;
  }
  changed.notify_all();
  first.join();
  second.join();
  CHECK(second_started);
  CHECK(fs::is_regular_file(root / "engine" / "toolkit" / "solo" / "toolkit.toml"));
  fs::remove_all(tmp, ec);
}

TEST_CASE("an install waits for one in another process: the toolkits folder's lock file (#212)") {
  const fs::path tmp = fs::temp_directory_path() / "paperboat_toolkit_across_processes";
  std::error_code ec;
  fs::remove_all(tmp, ec);
  const fs::path root = tmp / "repo";
  const fs::path source = tmp / "source-solo";
  write_file(source / "toolkit.toml", "name = \"solo\"\noptional = true\nregister = [\"register_solo\"]\n");
  write_file(source / "CMakeLists.txt", "add_library(paperboat_fixture_solo INTERFACE)\n");
  write_file(root / "toolkits.toml",
             "[[toolkits]]\nname = \"solo\"\nkind = \"optional\"\nrepo = \"" + source.generic_string() + "\"\n");
  const DataDir data(root);

  // another process's install, as the lock file sees it: an flock on its own open of the file
  fs::create_directories(root / "engine" / "toolkit");
  const int other = ::open((root / "engine" / "toolkit" / ".install.lock").c_str(), O_RDWR | O_CREAT, 0600);
  REQUIRE(other >= 0);
  REQUIRE(::flock(other, LOCK_EX) == 0);
  std::atomic<bool> started = false, waiting = false;
  std::thread ours([&] {
    const auto r = install_toolkit("solo", "local", root, no_rebuild(), [&](std::string_view, std::string_view text) {
      if (text.starts_with("installing toolkit")) started = true;
      if (text.starts_with("waiting for another toolkit install")) waiting = true;
    });
    CHECK(r.ok);
  });
  std::this_thread::sleep_for(std::chrono::milliseconds(300));
  CHECK_FALSE(started);  // it waits for the other
  CHECK(waiting);  // and says so
  ::close(other);  // the other is done
  ours.join();
  CHECK(started);
  CHECK(fs::is_regular_file(root / "engine" / "toolkit" / "solo" / "toolkit.toml"));
  fs::remove_all(tmp, ec);
}

// The web parts the page loads (simplicial#400, paperboat#452): an installed toolkit's (`toolkit install` bundles it into
// its folder's web-dist/), else the one a station module's build put in $PAPERBOAT_HOME/web-parts/<name>@<version>/ for
// a toolkit it links from the build image (the newest version of each); nothing else, and only a folder with index.js.
TEST_CASE("web parts: an installed toolkit's, else the newest a module build put in the paperboat home") {
  const fs::path tmp = fs::temp_directory_path() / ("paperboat_web_parts_" + std::to_string(::getpid()));
  std::error_code ec;
  fs::remove_all(tmp, ec);
  const fs::path release = tmp / "simplicial", home = tmp / "home";
  write_file(release / "lib" / "cmake" / "Paperboat" / "PaperboatConfig.cmake", "# an installed SDK\n");
  Env env;
  env.set("PAPERBOAT_HOME", home.string());
  REQUIRE(paperboat::toolkit::toolkits_dir(release) == home / "toolkits");
  CHECK(paperboat::toolkit::web_parts(release).empty());

  write_file(home / "toolkits" / "opencv" / "web-dist" / "index.js", "export function register() {}\n");
  write_file(home / "toolkits" / "meshop" / "toolkit.toml", "name = \"meshop\"\n");  // installed, no web part
  write_file(home / "web-parts" / "opencv@0.2.2" / "index.js", "// the module's: the installed one comes first\n");
  write_file(home / "web-parts" / "control@0.3.0" / "index.js", "// older\n");
  write_file(home / "web-parts" / "control@0.10.0" / "index.js", "// newest\n");
  write_file(home / "web-parts" / "control@0.10.0" / "index.css", ".x {}\n");
  write_file(home / "web-parts" / "optimization@0.1.1" / "index.css", "/* no bundle */\n");
  write_file(home / "web-parts" / "noversion" / "index.js", "\n");
  write_file(home / "web-parts" / ".hidden@1.0.0" / "index.js", "\n");
  write_file(home / "web-parts" / "bad name@1.0.0" / "index.js", "\n");
  write_file(home / "web-parts" / "stray.js", "\n");

  const auto parts = paperboat::toolkit::web_parts(release);
  REQUIRE(parts.size() == 2);
  CHECK(parts[0].name == "control");
  CHECK(parts[0].dir == home / "web-parts" / "control@0.10.0");
  CHECK(parts[0].version == "0.10.0");
  CHECK(parts[1].name == "opencv");
  CHECK(parts[1].dir == home / "toolkits" / "opencv" / "web-dist");
  CHECK(parts[1].version.empty());
  CHECK(paperboat::toolkit::web_part_dir(release, "control") == home / "web-parts" / "control@0.10.0");
  CHECK(paperboat::toolkit::web_part_dir(release, "opencv") == home / "toolkits" / "opencv" / "web-dist");
  for (const char* none : {"meshop", "optimization", "noversion", ".hidden", "..", "bad name", ""})
    CHECK(paperboat::toolkit::web_part_dir(release, none).empty());

  // what the page server serves of them: index.js and index.css only, and never through a link out of their folders
  using paperboat::toolkit::web_part_file;
  CHECK(web_part_file(release, "opencv", "index.js") ==
        fs::canonical(home / "toolkits" / "opencv" / "web-dist" / "index.js"));
  CHECK(web_part_file(release, "control", "index.css") ==
        fs::canonical(home / "web-parts" / "control@0.10.0" / "index.css"));
  CHECK(web_part_file(release, "opencv", "index.css").empty());  // it has none
  for (const char* other : {"toolkit.toml", "../toolkit.toml", "../../toolkits/meshop/toolkit.toml", "", "index.js/"})
    CHECK(web_part_file(release, "opencv", other).empty());
  write_file(tmp / "outside" / "index.js", "// not a toolkit's\n");
  fs::create_directories(home / "toolkits" / "linked");
  fs::create_directory_symlink(tmp / "outside", home / "toolkits" / "linked" / "web-dist");
  fs::create_directories(home / "toolkits" / "filelink" / "web-dist");
  fs::create_symlink(tmp / "outside" / "index.js", home / "toolkits" / "filelink" / "web-dist" / "index.js");
  CHECK(web_part_file(release, "linked", "index.js").empty());
  CHECK(web_part_file(release, "filelink", "index.js").empty());
  fs::remove_all(tmp, ec);
}

// QA of P8 (paperboat#260), B1: the message names exactly what to install, for this computer's system
TEST_CASE("a missing CMake or compiler comes with the command that installs it on each system") {
  using paperboat::toolkit::plugin_build_tools_command;
  const std::string fedora = "NAME=\"Fedora Linux\"\nID=fedora\nVERSION_ID=43\n";
  const std::string ubuntu = "NAME=\"Ubuntu\"\nID=ubuntu\nID_LIKE=debian\n";
  const std::string rocky = "ID=\"rocky\"\nID_LIKE=\"rhel centos fedora\"\n";
  CHECK(plugin_build_tools_command(true, true, "linux", fedora) == "sudo dnf install cmake gcc-c++");
  CHECK(plugin_build_tools_command(true, false, "linux", fedora) == "sudo dnf install cmake");
  CHECK(plugin_build_tools_command(false, true, "linux", rocky) == "sudo dnf install gcc-c++");
  CHECK(plugin_build_tools_command(true, true, "linux", ubuntu) == "sudo apt install cmake g++");
  CHECK(plugin_build_tools_command(true, true, "linux", "ID=debian\n") == "sudo apt install cmake g++");
  CHECK(plugin_build_tools_command(true, true, "linux", "ID=opensuse-tumbleweed\nID_LIKE=\"opensuse suse\"\n") ==
        "sudo zypper install cmake gcc-c++");
  CHECK(plugin_build_tools_command(true, true, "linux", "ID=arch\n") == "sudo pacman -S cmake gcc");
  CHECK(plugin_build_tools_command(true, true, "linux", "ID=alpine\n") == "sudo apk add cmake g++");
  // a system it doesn't know: the common ones, each named
  CHECK(
      plugin_build_tools_command(true, true, "linux", "ID=nixos\n") ==
      "sudo dnf install cmake gcc-c++ (Fedora), sudo apt install cmake g++ (Debian, Ubuntu), or your system's packages for CMake and a C++ compiler");
  CHECK(plugin_build_tools_command(true, true, "macos", "") == "xcode-select --install, then brew install cmake");
  CHECK(plugin_build_tools_command(false, true, "macos", "") == "xcode-select --install");
  CHECK(plugin_build_tools_command(true, false, "macos", "") == "brew install cmake");
  CHECK(
      plugin_build_tools_command(true, true, "windows", "") ==
      "winget install Kitware.CMake, then Visual Studio Build Tools with \"Desktop development with C++\" (winget install Microsoft.VisualStudio.2022.BuildTools)");
  CHECK(plugin_build_tools_command(true, false, "windows", "") == "winget install Kitware.CMake");
  CHECK(plugin_build_tools_command(false, false, "linux", fedora).empty());
}
