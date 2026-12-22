// The hubs the page's File › Open lists (hubs.hpp), with a stand-in `paperboat hub list --json`.
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <optional>

#include <catch2/catch_test_macros.hpp>

#include "paperboat/core/hubs.hpp"
#include "paperboat/core/process.hpp"
#include "paperboat/core/station_manager.hpp"

namespace fs = std::filesystem;
namespace core = paperboat::core;
namespace hubs = paperboat::core::hubs;

namespace {

void write(const fs::path& p, const std::string& text = "{}") {
  fs::create_directories(p.parent_path());
  std::ofstream(p) << text;
}

}  // namespace

TEST_CASE("a hub's tree: folders first, no dot entries or node_modules") {
  const fs::path root = fs::temp_directory_path() / "pb_hubs_tree";
  fs::remove_all(root);
  write(root / "b.psf");
  write(root / "a" / "x.pst");
  write(root / "a" / "notes.md");
  write(root / ".paperboat" / "hub.toml");
  write(root / "node_modules" / "k.psf");
  const auto got = hubs::files(root);
  REQUIRE(got == nlohmann::json::parse(R"([
    {"path": "a", "kind": "folder"}, {"path": "a/notes.md", "kind": "file"}, {"path": "a/x.pst", "kind": "file"},
    {"path": "b.psf", "kind": "file"}])"));
  fs::remove_all(root);
}

TEST_CASE(
    "node_modules in another case: hidden where the disk doesn't tell case apart (macOS's), listed where it does") {
  const fs::path root = fs::temp_directory_path() / "pb_hubs_case";
  fs::remove_all(root);
  write(root / "Node_Modules" / "k.psf");
  write(root / "b.psf");
  const bool blind = fs::exists(root / "NODE_MODULES");  // the same folder there
  const auto got = hubs::files(root);
  if (blind) {
    // it is node_modules there (Node finds it as one): out of the tree, and no path into it
    CHECK(got == nlohmann::json::parse(R"([{"path": "b.psf", "kind": "file"}])"));
    CHECK_FALSE(hubs::inside(root, "Node_Modules/k.psf"));
    CHECK_FALSE(hubs::inside(root, "NODE_MODULES/k.psf"));
    CHECK_FALSE(hubs::inside(root, "NODE_MODULES/new.psf"));
  } else {
    // a folder of its own there, which no tool takes for node_modules: listed as before
    CHECK(got == nlohmann::json::parse(R"([{"path": "Node_Modules", "kind": "folder"},
      {"path": "Node_Modules/k.psf", "kind": "file"}, {"path": "b.psf", "kind": "file"}])"));
    CHECK(hubs::inside(root, "Node_Modules/k.psf"));
  }
  CHECK_FALSE(hubs::inside(root, "node_modules/k.psf"));
  fs::remove_all(root);
}

TEST_CASE("a hub's tree lists a linked file that stays in it, not one that points out of it") {
  const fs::path base = fs::temp_directory_path() / "pb_hubs_links", root = base / "hub";
  fs::remove_all(base);
  write(root / "a.psf");
  write(base / "outside.txt");
  fs::create_symlink(root / "a.psf", root / "in.psf");
  fs::create_symlink(base / "outside.txt", root / "out.txt");
  const auto got = hubs::files(root);
  REQUIRE(got == nlohmann::json::parse(R"([{"path": "a.psf", "kind": "file"}, {"path": "in.psf", "kind": "file"}])"));
  CHECK_FALSE(hubs::inside(root, "out.txt"));  // what the tree would have offered, and /hub/open refused
  fs::remove_all(base);
}

TEST_CASE("a path in a hub stays in it and out of .paperboat") {
  const fs::path root = fs::temp_directory_path() / "pb_hubs_inside";
  fs::remove_all(root);
  write(root / "flows" / "a.psf");
  CHECK(hubs::inside(root, "flows/a.psf") == fs::weakly_canonical(root / "flows" / "a.psf"));
  CHECK(hubs::inside(root, "new.psf"));  // a file Save as makes
  CHECK_FALSE(hubs::inside(root, ""));
  CHECK_FALSE(hubs::inside(root, "../a.psf"));
  CHECK_FALSE(hubs::inside(root, "flows/../../a.psf"));
  CHECK_FALSE(hubs::inside(root, "/etc/passwd"));
  CHECK_FALSE(hubs::inside(root, ".paperboat/hub.toml"));
  fs::create_directory_symlink(fs::temp_directory_path(), root / "out");
  CHECK_FALSE(hubs::inside(root, "out/a.psf"));  // a link out of the hub
  fs::remove_all(root);
}

TEST_CASE("the hubs come from paperboat hub list --json; none without it") {
  const fs::path dir = fs::temp_directory_path() / "pb_hubs_list";
  fs::remove_all(dir);
  write(dir / "lab" / "p" / "one.psf");
  write(dir / "lab" / "two.psf");
  write(dir / "lab" / "st.pst");
  const fs::path cli = dir / "paperboat";
  write(
      cli,
      "#!/bin/sh\n[ \"$1 $2 $3\" = \"hub list --json\" ] || exit 2\ncat <<'EOF'\n"
      "[{\"id\": \"h1\", \"name\": \"lab\", \"path\": \"" +
          (dir / "lab").string() +
          "\", \"place\": \"local\", \"shown\": \"~/lab\","
          " \"conflicts\": [\"a (conflicted copy).psf\"]},\n"
          " {\"id\": \"h2\", \"name\": \"gone\", \"path\": \"/nowhere/gone\", \"place\": \"dropbox\", \"shown\": \"/nowhere/gone\", \"missing\": true},\n"
          " {\"name\": \"no id\"}]\nEOF\n");
  fs::permissions(cli, fs::perms::owner_all);
  const auto got = hubs::list(cli.string());
  REQUIRE(got.size() == 2);
  CHECK(got[0] == nlohmann::json{{"id", "h1"},
                                 {"name", "lab"},
                                 {"place", "local"},
                                 {"path", "~/lab"},
                                 {"psf", 2},
                                 {"pst", 1},
                                 {"conflicts", 1}});
  CHECK(got[1]["missing"] == true);
  CHECK(got[1]["place"] == "dropbox");
  CHECK(hubs::list((dir / "no-such-paperboat").string()).empty());  // no Malachite, no hub
  write(cli, "#!/bin/sh\necho 'malachite: not installed' >&2\nexit 1\n");
  CHECK(hubs::list(cli.string()).empty());
  fs::remove_all(dir);
}

TEST_CASE("the examples come from paperboat example list; none without it; open says why it can't") {
  const fs::path dir = fs::temp_directory_path() / "pb_hubs_examples";
  fs::remove_all(dir);
  const fs::path cli = dir / "paperboat";
  write(
      cli,
      "#!/bin/sh\n"
      "if [ \"$*\" = \"example list --app simplicial --json\" ]; then cat <<'EOF'\n"
      "[{\"id\": \"simplicial/09-modular-synth-cpp\", \"app\": \"simplicial\", \"kind\": \"simplicial\", \"name\": \"09 Modular Synth\","
      " \"description\": \"A synth\", \"path\": \"/x/09\"}, {\"name\": \"no id\"}]\nEOF\n"
      "elif [ \"$*\" = \"example open simplicial/09-modular-synth-cpp --json\" ]; then\n"
      "  echo '{\"id\": \"simplicial/09-modular-synth-cpp\", \"path\": \"/home/me/09\", \"session\": \"s1\"}'\n"
      "elif [ \"$*\" = \"example open simplicial/09-modular-synth-cpp --to /home/me/work --json\" ]; then\n"
      "  echo '{\"id\": \"simplicial/09-modular-synth-cpp\", \"path\": \"/x/09\", \"session\": \"s2\"}'\n"
      "elif [ \"$*\" = \"example copy simplicial/09-modular-synth-cpp --to /home/me/my work --open --json\" ]; then\n"
      "  echo '{\"id\": \"simplicial/09-modular-synth-cpp\", \"path\": \"/home/me/my work/09\", \"session\": \"s3\"}'\n"
      "elif [ \"$2\" = copy ]; then echo '{\"error\": \"/home/me/09 is there already; copy it to another folder\"}'; exit 2\n"
      "elif [ \"$2\" = open ]; then echo '{\"error\": \"no example simplicial/nope\"}'; exit 2\n"
      "else exit 1; fi\n");
  fs::permissions(cli, fs::perms::owner_all);
  const auto got = hubs::examples(cli.string());
  REQUIRE(got.size() == 1);
  CHECK(got[0]["name"] == "09 Modular Synth");
  CHECK(hubs::open_example(cli.string(), "simplicial/09-modular-synth-cpp") ==
        nlohmann::json{{"id", "simplicial/09-modular-synth-cpp"}, {"path", "/home/me/09"}, {"session", "s1"}});
  CHECK(hubs::open_example(cli.string(), "simplicial/nope") == nlohmann::json{{"error", "no example simplicial/nope"}});
  CHECK(hubs::open_example(cli.string(), "--help").contains("error"));  // never a flag for the CLI
  CHECK(hubs::open_example(cli.string(), "simplicial/09-modular-synth-cpp", "/home/me/work")["session"] == "s2");
  CHECK(hubs::copy_example(cli.string(), "simplicial/09-modular-synth-cpp", "/home/me/my work") ==
        nlohmann::json{{"id", "simplicial/09-modular-synth-cpp"}, {"path", "/home/me/my work/09"}, {"session", "s3"}});
  CHECK(hubs::copy_example(cli.string(), "simplicial/09-modular-synth-cpp", "/home/me") ==
        nlohmann::json{{"error", "/home/me/09 is there already; copy it to another folder"}});
  // a bad folder never reaches the CLI: the guard's words, not the fake's
  for (const std::string bad : {"", "-rf", "--to=/x", "relative/dir"}) {
    const auto r = hubs::copy_example(cli.string(), "simplicial/09-modular-synth-cpp", bad);
    CHECK((r["error"] == "no folder" || r["error"] == bad + " is not an absolute folder"));
  }
  CHECK(hubs::open_example(cli.string(), "simplicial/09-modular-synth-cpp", "-x") ==
        nlohmann::json{{"error", "-x is not an absolute folder"}});
  fs::remove_all(dir);
}

TEST_CASE(
    "examples of packages you don't have: listed with --index, open says the install, the plan says what it adds") {
  const fs::path dir = fs::temp_directory_path() / "pb_hubs_index_examples";
  fs::remove_all(dir);
  const fs::path cli = dir / "paperboat";
  write(
      cli,
      "#!/bin/sh\n"
      "if [ \"$*\" = \"example list --app simplicial --index --json\" ]; then cat <<'EOF'\n"
      "[{\"id\": \"optimization/opt-01\", \"app\": \"simplicial\", \"name\": \"Beam sizing (QP)\", \"description\": \"\","
      " \"source\": \"index\", \"package\": \"optimization\", \"version\": \"0.2.0\", \"index\": \"paperboatlab\", \"path\": null}]\nEOF\n"
      "elif [ \"$*\" = \"example open optimization/opt-01 --json\" ]; then\n"
      "  echo '{\"error\": \"optimization/opt-01 is in optimization, which you do not have\", \"install\": {\"package\": \"optimization\", \"version\": \"0.2.0\", \"command\": \"paperboat package install optimization\"}}'; exit 2\n"
      "elif [ \"$*\" = \"package install optimization --dry-run --json\" ]; then\n"
      "  echo '{\"dry_run\": true, \"ok\": true, \"package\": \"optimization\", \"addons\": [{\"kind\": \"toolkit\", \"name\": \"optimization\", \"state\": \"install\"}]}'\n"
      "elif [ \"$1 $2\" = \"package install\" ]; then echo '{\"error\": \"no package nope in the indexes\"}'; exit 2\n"
      "else exit 1; fi\n");
  fs::permissions(cli, fs::perms::owner_all);
  const auto got = hubs::examples(cli.string());
  REQUIRE(got.size() == 1);
  CHECK(got[0]["source"] == "index");
  CHECK(got[0]["package"] == "optimization");
  const auto open = hubs::open_example(cli.string(), "optimization/opt-01");
  CHECK(open["error"] == "optimization/opt-01 is in optimization, which you do not have");
  CHECK(open["install"]["package"] == "optimization");
  CHECK(open["install"]["version"] == "0.2.0");
  const auto plan = hubs::package_plan(cli.string(), "optimization");
  REQUIRE(plan["addons"].size() == 1);
  CHECK(plan["addons"][0]["kind"] == "toolkit");
  CHECK(hubs::package_plan(cli.string(), "nope") == nlohmann::json{{"error", "no package nope in the indexes"}});
  for (const std::string bad : {"", "-x", "--help", "Opt", "a b", "x@1.0"})  // never reaches the CLI
    CHECK(hubs::package_plan(cli.string(), bad) == nlohmann::json{{"error", "no package named"}});
  CHECK(hubs::copy_example(cli.string(), "--help", "/home/me").contains("error"));
  CHECK(hubs::examples((dir / "no-such-paperboat").string()).empty());  // no Paperboat, no examples
  CHECK(hubs::open_example((dir / "no-such-paperboat").string(), "simplicial/09-modular-synth-cpp").contains("error"));
  write(cli, "#!/bin/sh\necho 'not json'\n");
  CHECK(hubs::examples(cli.string()).empty());
  fs::remove_all(dir);
}

namespace {

// A .pst as `paperboat pack` makes one: a zip with station.toml at its root.
void pack(const fs::path& pst, const std::string& name, const std::string& version, const std::string& revision = "") {
  fs::create_directories(pst.parent_path());
  const auto r = paperboat::core::ProcessRunner::run_sync(
      {"python3", "-c",
       "import sys, zipfile\nwith zipfile.ZipFile(sys.argv[1], 'w', zipfile.ZIP_DEFLATED) as z:\n"
       " z.writestr('station.toml', '[station]\\nformat = 0\\nname = \"' + sys.argv[2] + '\"\\nversion = \"' + sys.argv[3] + '\"\\n')\n"
       " z.writestr('revision.txt', sys.argv[4])",
       pst.string(), name, version, revision});
  REQUIRE(r.ok());
}

void station_folder(const fs::path& dir, const std::string& name, const std::string& version) {
  write(dir / "station.toml", "[station]\nformat = 0\nname = \"" + name + "\"\nversion = \"" + version + "\"\n");
}

}  // namespace

TEST_CASE("versions compare part by part") {
  CHECK(hubs::newer("0.10.0", "0.9.2"));
  CHECK(hubs::newer("1.0", "0.9.9"));
  CHECK(hubs::newer("0.2.1", "0.2"));
  CHECK_FALSE(hubs::newer("0.2.0", "0.2.0"));
  CHECK_FALSE(hubs::newer("0.1.9", "0.2.0"));
}

TEST_CASE("a .pst's station is its station.toml, read in the zip") {
  const fs::path dir = fs::temp_directory_path() / "pb_hubs_pst";
  fs::remove_all(dir);
  pack(dir / "cart-pole.pst", "cart-pole", "0.2.0");
  write(dir / "broken.pst", "not a zip");
  station_folder(dir / "dev", "pendulum", "0.3.0");
  const auto got = hubs::stations({dir / "cart-pole.pst", dir / "broken.pst", dir / "dev"});
  REQUIRE(got.size() == 2);
  CHECK(got[0].name == "pendulum");  // folders first: they need no packer
  CHECK(got[0].sha256.empty());
  CHECK(got[1].name == "cart-pole");
  CHECK(got[1].version == "0.2.0");
  CHECK(got[1].sha256.size() == 64);
  fs::remove_all(dir);
}

TEST_CASE("finding a flow's station: its path, the hub, installed, running, by name") {
  const fs::path hub = fs::temp_directory_path() / "pb_hubs_find";
  fs::remove_all(hub);
  pack(hub / "stations" / "cart-pole.pst", "cart-pole", "0.2.0");
  pack(hub / "old" / "cart-pole-0.1.pst", "cart-pole", "0.1.0");
  write(
      hub / "flows" / "here.psf",
      R"({"paperboat": 1, "station": {"name": "cart-pole", "version": "0.2.0", "path": "../stations/cart-pole.pst"}, "flow": {"nodes": [], "edges": []}})");
  write(
      hub / "flows" / "moved.psf",
      R"({"paperboat": 1, "station": {"name": "cart-pole", "version": "0.1.0", "path": "../cart-pole.pst"}, "flow": {"nodes": [], "edges": []}})");
  write(hub / "old.psf", R"({"paperboat": 0, "station": "cart-pole", "flow": {"nodes": [], "edges": []}})");
  write(hub / "lost.psf",
        R"({"paperboat": 1, "station": {"name": "pump-rig", "version": "0.1.0"}, "flow": {"nodes": [], "edges": []}})");
  write(hub / "ex.psf", R"({"paperboat": 1, "station": {"name": "thermostat"}, "flow": {"nodes": [], "edges": []}})");
  const hubs::Elsewhere outside{{{"/home/u/.paperboat/stations/thermostat", "thermostat", "0.1.0", "", 0, {}}},
                                {{"/tmp/run/pendulum", "pendulum", "0.4.0", "", 51302, {}}}};

  auto f = hubs::find(hub, "flows/here.psf", "", "", outside);
  CHECK(f["found"]["where"] == "path");
  CHECK(f["found"]["path"] == "stations/cart-pole.pst");
  CHECK(f["found"]["version"] == "0.2.0");
  CHECK(f["found"]["sha256"].get<std::string>().size() == 64);
  f = hubs::find(hub, "flows/moved.psf", "", "", outside);  // not at its path: the hub's, the exact version first
  CHECK(f["found"]["where"] == "workspace");
  CHECK(f["found"]["path"] == "old/cart-pole-0.1.pst");
  CHECK(hubs::find(hub, "old.psf", "", "", outside)["found"]["path"] ==
        "stations/cart-pole.pst");  // format 0: the newest
  CHECK(hubs::find(hub, "ex.psf", "", "", outside)["found"]["where"] == "installed");
  f = hubs::find({}, "", "pendulum", "", outside);
  CHECK(f["found"]["where"] == "running");
  CHECK(f["found"]["port"] == 51302);
  f = hubs::find(hub, "lost.psf", "", "", outside);
  CHECK(f["missing"] == nlohmann::json{{"name", "pump-rig"}, {"version", "0.1.0"}});
  CHECK(f["looked"].size() == 3);  // no path to look at: the hub, installed, running

  // the picker's tree: a station on each .pst, and each flow's parent (null and a warning when found nowhere)
  const auto tree = hubs::entries(hub, outside);
  const auto at = [&](const std::string& p) {
    for (const auto& e : tree)
      if (e["path"] == p) return e;
    return nlohmann::json();
  };
  const auto package = hubs::stations({hub / "stations" / "cart-pole.pst"});
  REQUIRE(package.size() == 1);
  CHECK(at("stations/cart-pole.pst")["station"] ==
        nlohmann::json{{"name", "cart-pole"}, {"version", "0.2.0"}, {"sha256", package.front().sha256}});
  CHECK(at("flows/here.psf")["parent"] == "stations/cart-pole.pst");
  CHECK(at("flows/here.psf")["station"]["path"] == "../stations/cart-pole.pst");
  CHECK(at("old.psf")["station"] == nlohmann::json{{"name", "cart-pole"}});
  CHECK(at("lost.psf")["parent"].is_null());
  CHECK(at("lost.psf")["warn"] == "pump-rig 0.1.0 not found");
  CHECK_FALSE(at("ex.psf").contains("parent"));  // found, outside the hub: not nested
  CHECK_FALSE(at("flows").contains("mtime"));  // a folder has no time
  fs::remove_all(hub);
}

TEST_CASE("every file in a listing says when it was written, to the second") {
  const fs::path hub = fs::temp_directory_path() / "pb_hubs_mtime";
  fs::remove_all(hub);
  write(hub / "flows" / "old.psf", R"({"paperboat": 1, "station": {"name": "x"}, "flow": {"nodes": [], "edges": []}})");
  write(hub / "flows" / "new.psf", R"({"paperboat": 1, "station": {"name": "x"}, "flow": {"nodes": [], "edges": []}})");
  write(hub / "notes.md");
  const auto now = fs::file_time_type::clock::now();
  fs::last_write_time(hub / "flows" / "old.psf", now - std::chrono::hours(48));
  fs::last_write_time(hub / "flows" / "new.psf", now - std::chrono::seconds(30));
  const std::int64_t clock =
      std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
  const auto tree = hubs::entries(hub, {});
  const auto at = [&](const std::string& p) {
    for (const auto& e : tree)
      if (e["path"] == p) return e;
    return nlohmann::json();
  };
  CHECK(std::abs(at("flows/old.psf")["mtime"].get<std::int64_t>() - (clock - 48 * 3600)) <= 5);
  CHECK(std::abs(at("flows/new.psf")["mtime"].get<std::int64_t>() - (clock - 30)) <= 5);
  CHECK(at("notes.md").contains("mtime"));
  CHECK_FALSE(at("flows").contains("mtime"));
  fs::remove_all(hub);
}

TEST_CASE("a shared hub's listing is annotated from its own stations alone") {
  const fs::path hub = fs::temp_directory_path() / "pb_hubs_shared";
  fs::remove_all(hub);
  pack(hub / "stations" / "cart-pole.pst", "cart-pole", "0.2.0");
  write(
      hub / "flows" / "here.psf",
      R"({"paperboat": 1, "station": {"name": "cart-pole", "version": "0.2.0", "path": "../stations/cart-pole.pst"}, "flow": {"nodes": [], "edges": []}})");
  write(hub / "flows" / "named.psf",
        R"({"paperboat": 1, "station": {"name": "cart-pole"}, "flow": {"nodes": [], "edges": []}})");
  write(hub / "flows" / "installed.psf",
        R"({"paperboat": 1, "station": {"name": "thermostat"}, "flow": {"nodes": [], "edges": []}})");
  write(hub / "flows" / "sketch.psf",
        R"({"paperboat": 1, "station": {"name": "scratchpad"}, "flow": {"nodes": [], "edges": []}})");
  auto rows = hubs::files(hub);
  const auto package = hubs::stations({hub / "stations" / "cart-pole.pst"});
  REQUIRE(package.size() == 1);
  hubs::annotate(rows, hub, {{"stations/cart-pole.pst", "cart-pole", "0.2.0", package.front().sha256, 0, {}}}, {});
  const auto at = [&](const std::string& p) {
    for (const auto& e : rows)
      if (e["path"] == p) return e;
    return nlohmann::json();
  };
  CHECK(at("stations/cart-pole.pst")["station"] ==
        nlohmann::json{{"name", "cart-pole"}, {"version", "0.2.0"}, {"sha256", package.front().sha256}});
  CHECK(at("flows/here.psf")["parent"] == "stations/cart-pole.pst");
  CHECK(at("flows/named.psf")["parent"] == "stations/cart-pole.pst");  // by name, in the hub
  CHECK(
      at("flows/installed.psf")["parent"].is_null());  // a shared hub looks nowhere else: not this computer's stations
  CHECK(at("flows/installed.psf")["warn"] == "thermostat not found");
  CHECK(at("flows/sketch.psf")["station"] == nlohmann::json{{"name", "scratchpad"}});
  CHECK(at("flows/here.psf").contains("mtime"));
  fs::remove_all(hub);
}

TEST_CASE("a file named on the command line is a path in the hub or folder it is in, or none") {
  const fs::path base = fs::temp_directory_path() / "pb_hubs_path_in", root = base / "hub";
  fs::remove_all(base);
  write(root / "stations" / "tiny.pst");
  write(root / ".paperboat" / "x.pst");
  write(base / "outside.pst");
  fs::create_symlink(base / "outside.pst", root / "link.pst");
  CHECK(hubs::path_in(root, root / "stations" / "tiny.pst") == "stations/tiny.pst");
  CHECK(hubs::path_in(root, root / "stations" / ".." / "stations" / "tiny.pst") == "stations/tiny.pst");
  CHECK_FALSE(hubs::path_in(root, base / "outside.pst"));  // another folder
  CHECK_FALSE(hubs::path_in(root, root / "stations"));  // a folder
  CHECK_FALSE(hubs::path_in(root, root / "stations" / "none.pst"));  // no file
  CHECK_FALSE(hubs::path_in(root, root / ".paperboat" / "x.pst"));  // a dot entry
  CHECK_FALSE(hubs::path_in(root, root / "link.pst"));  // a link out of it
  fs::remove_all(base);
}

TEST_CASE("a packaged host is reused only for its exact archive path and digest") {
  const auto saved_home = std::getenv("HOME") ? std::optional<std::string>(std::getenv("HOME")) : std::nullopt;
  const fs::path dir = fs::temp_directory_path() / "pb_hubs_package_identity";
  fs::remove_all(dir);
  fs::create_directories(dir / "home");
  setenv("HOME", (dir / "home").c_str(), 1);
  struct RestoreHome {
    std::optional<std::string> home;
    ~RestoreHome() {
      if (home) setenv("HOME", home->c_str(), 1);
      else unsetenv("HOME");
    }
  } restore{saved_home};

  const fs::path hub = dir / "hub";
  const fs::path selected = hub / "tiny.pst";
  const fs::path sibling = hub / "another" / "tiny.pst";
  pack(selected, "tiny", "1.0.0", "old module");
  const auto original = hubs::stations({selected});
  REQUIRE(original.size() == 1);
  const fs::path extracted = core::StationManager::user_stations_dir() / "tiny";
  const fs::path flow = hub / "flows" / "tiny.psf";
  write(flow, "{\"paperboat\":1,\"station\":{\"name\":\"tiny\",\"version\":\"1.0.0\",\"sha256\":\"" +
                  original.front().sha256 + "\",\"path\":\"../tiny.pst\"},\"flow\":{\"nodes\":[],\"edges\":[]}}");
  hubs::StationInfo old_host{extracted, "tiny", "1.0.0", original.front().sha256, 51302, selected};
  hubs::Elsewhere outside{{}, {old_host}};

  auto found = hubs::find(hub, "flows/tiny.psf", "", "", outside);
  CHECK(found["found"]["port"] == 51302);
  found = hubs::find(hub, "tiny.pst", "", "", outside);
  CHECK(found["found"]["port"] == 51302);

  pack(selected, "tiny", "1.0.0", "replacement module");
  const auto replacement = hubs::stations({selected});
  REQUIRE(replacement.size() == 1);
  REQUIRE(replacement.front().sha256 != original.front().sha256);
  found = hubs::find(hub, "flows/tiny.psf", "", "", outside);
  CHECK(found["found"]["sha256"] == replacement.front().sha256);
  CHECK_FALSE(found["found"].contains("port"));

  pack(sibling, "tiny", "1.0.0", "replacement module");
  found = hubs::find(hub, "another/tiny.pst", "", "", outside);
  CHECK(found["found"]["sha256"] == replacement.front().sha256);
  CHECK_FALSE(found["found"].contains("port"));  // same name, version and bytes at a different source path

  outside.running.push_back({extracted, "tiny", "1.0.0", replacement.front().sha256, 51303, selected});
  found = hubs::find(hub, "tiny.pst", "", "", outside);
  CHECK(found["found"]["port"] == 51303);  // the changed export is now running, and an unchanged open reuses it

  pack(hub / "scratchpad.pst", "scratchpad", "1.0.0", "packaged namesake");
  outside.running.push_back(
      {core::StationManager::user_stations_dir() / "scratchpad", "scratchpad", "1.0.0", "", 51301, {}});
  found = hubs::find(hub, "scratchpad.pst", "", "", outside);
  CHECK(found["found"]["name"] == "scratchpad");
  CHECK_FALSE(found["found"].contains("port"));  // a bare scratchpad isn't this packaged namesake
  fs::remove_all(dir);
}

TEST_CASE("a station in a folder is running only when one runs from that folder, not a twin elsewhere") {
  // an example and its copy: the same name and version in two folders, the copy's station running
  const fs::path dir = fs::temp_directory_path() / "pb_hubs_twins";
  fs::remove_all(dir);
  station_folder(dir / "a" / "scratchpad", "scratchpad", "9.9.9-twin");
  station_folder(dir / "b" / "scratchpad", "scratchpad", "9.9.9-twin");
  write(
      dir / "a" / "here.psf",
      R"({"paperboat": 1, "station": {"name": "scratchpad", "version": "9.9.9-twin", "path": "scratchpad"}, "flow": {"nodes": [], "edges": []}})");
  const hubs::Elsewhere outside{{}, {{dir / "b" / "scratchpad", "scratchpad", "9.9.9-twin", "", 51302, {}}}};

  auto f = hubs::find(dir / "a", "", "scratchpad", "9.9.9-twin", outside);
  CHECK(f["found"]["where"] == "workspace");
  CHECK_FALSE(f["found"].contains("port"));  // b's station isn't a's
  f = hubs::find(dir / "a", "here.psf", "", "", outside);
  CHECK(f["found"]["where"] == "path");
  CHECK_FALSE(f["found"].contains("port"));
  f = hubs::find(dir / "b", "", "scratchpad", "9.9.9-twin", outside);
  CHECK(f["found"]["port"] == 51302);  // its own, running
  f = hubs::find(dir / "b", "", "scratchpad", "9.9.9-twin",
                 {{}, {{dir / "a" / ".." / "b" / "scratchpad", "scratchpad", "9.9.9-twin", "", 51303, {}}}});
  CHECK(f["found"]["port"] == 51303);  // the same folder, however it is spelled
  fs::remove_all(dir);
}
