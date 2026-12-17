#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>

#include <catch2/catch_test_macros.hpp>

#include "paperboat/core/station_manager.hpp"
#include "paperboat/toolkit/update.hpp"

namespace fs = std::filesystem;
namespace core = paperboat::core;
namespace tk = paperboat::toolkit;

TEST_CASE("update: a checkout is fast-forwarded, and refused when dirty or diverged") {
  const fs::path tmp = fs::temp_directory_path() / "paperboat_update_test";
  std::error_code ec;
  fs::remove_all(tmp, ec);
  fs::create_directories(tmp / "origin");
  const auto sh = [](const std::string& c) { return std::system(c.c_str()) == 0; };
  const auto git = [](const fs::path& d) { return "git -C '" + d.string() + "' "; };
  const auto commit = [&](const fs::path& d, const std::string& file, const std::string& msg) {
    std::ofstream(d / file) << msg;
    return sh(git(d) + "add -A && " + git(d) + "-c user.email=t@e.com -c user.name=t commit -qm " + msg);
  };
  REQUIRE(sh(git(tmp / "origin") + "init -q -b main"));
  REQUIRE(commit(tmp / "origin", "a.txt", "one"));
  REQUIRE(sh("git clone -q '" + (tmp / "origin").string() + "' '" + (tmp / "work").string() + "'"));
  const fs::path work = tmp / "work";

  CHECK(tk::check_checkout(tmp).error == "not a git checkout");
  auto st = tk::check_checkout(work);
  CHECK(st.error.empty());
  CHECK(st.branch == "main");
  CHECK(st.behind == 0);
  CHECK(tk::pull_checkout(work).message == "up to date");

  REQUIRE(commit(tmp / "origin", "b.txt", "two"));
  st = tk::check_checkout(work);
  CHECK(st.behind == 1);
  REQUIRE(st.incoming.size() == 1);
  CHECK(st.incoming[0] == "two");

  std::ofstream(work / "a.txt") << "edited";  // a tracked file with changes: no pull
  CHECK(tk::check_checkout(work).dirty);
  CHECK_FALSE(tk::pull_checkout(work).ok);
  REQUIRE(sh(git(work) + "checkout -q a.txt"));

  std::vector<std::string> changed;
  CHECK(tk::pull_checkout(work, &changed).ok);
  CHECK(changed == std::vector<std::string>{"b.txt"});
  CHECK(fs::is_regular_file(work / "b.txt"));
  CHECK(tk::check_checkout(work).behind == 0);

  REQUIRE(commit(tmp / "origin", "c.txt", "three"));  // both sides moved: diverged
  REQUIRE(commit(work, "d.txt", "local"));
  const auto r = tk::pull_checkout(work);
  CHECK_FALSE(r.ok);
  CHECK(r.message.starts_with("diverged"));

  fs::remove_all(tmp, ec);
}

TEST_CASE("toolkit_examples finds the examples an installed toolkit ships") {
  unsetenv("PAPERBOAT_ROOT");
  const fs::path tmp = fs::temp_directory_path() / "paperboat_toolkit_examples_test";
  std::error_code ec;
  fs::remove_all(tmp, ec);
  const fs::path root = tmp / "repo";
  fs::create_directories(root / "engine" / "toolkit" / "foo" / "examples" / "foo-01-demo");
  fs::create_directories(root / "engine" / "toolkit" / "foo" / "examples" / "not-a-station");
  std::ofstream(root / "engine" / "toolkit" / "foo" / "examples" / "foo-01-demo" / "station.toml")
      << "[station]\nformat = 0\nname = \"foo-01-demo\"\nversion = \"0.1.0\"\nengine = \">=0.1\"\n"
         "language = \"cpp\"\nrun = \"build/foo\"\nport = 8791\ndescriptor = \"descriptor.toml\"\n";
  std::ofstream(root / "engine" / "toolkit" / "foo" / "examples" / "foo-01-demo" / "descriptor.toml")
      << "domain = \"foo\"\n[graph]\nnodes = []\nedges = []\n";

  CHECK(core::StationManager::toolkit_examples(root) ==
        std::vector<fs::path>{root / "engine" / "toolkit" / "foo" / "examples" / "foo-01-demo"});
  fs::remove_all(tmp, ec);
}
