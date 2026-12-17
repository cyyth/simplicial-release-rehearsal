#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>
#include <nlohmann/json.hpp>

#include "paperboat/toolkit/descriptor.hpp"
#include "paperboat/toolkit/installer.hpp"
#include "rig.hpp"
#include "stand_in_paperboat.hpp"

namespace tk = paperboat::toolkit;
using Catch::Matchers::ContainsSubstring;

namespace {

// Puts [[blocks]] entries under a minimal descriptor header.
std::string descriptor(const std::string& blocks) { return "domain = \"test\"\n" + blocks; }

// The "test" domain's own blocks, defined in code as a domain does (GUIDELINES §6).
struct Motor final : tk::Block {
  explicit Motor(const tk::Values& params) : max(tk::get_or(params, "max_force")) {}
  tk::Values step(const tk::Context&, const tk::Values& in) override {
    return {{"x", std::min(tk::get_or(in, "force"), max)}};
  }
  double max;
};
struct Bird final : tk::Block {
  tk::Values step(const tk::Context&, const tk::Values&) override { return {{"y", 1.0}}; }
};

const tk::Registry& test_registry() {
  static const tk::Registry registry = [] {
    tk::Registry r = tk::builtins();
    r.add(tk::define_block<Motor>("test", {.type = "motor",
                                           .label = "Motor",
                                           .kind = tk::Kind::Source,
                                           .inputs = {{"force"}},
                                           .outputs = {{"x"}},
                                           .params = {{.id = "max_force", .default_value = 50}}}));
    r.add(
        tk::define_block<Bird>("test", {.type = "bird", .label = "Bird", .kind = tk::Kind::Probe, .outputs = {{"y"}}}));
    return r;
  }();
  return registry;
}

}  // namespace

TEST_CASE("the fixture descriptors load, and their toolkit blocks can be made") {
  int seen = 0;
  for (const auto& file : std::filesystem::directory_iterator(PAPERBOAT_TEST_DATA)) {
    if (file.path().extension() != ".toml") continue;
    ++seen;
    INFO(file.path().string());
    const auto catalog = tk::load_descriptor_file(file.path(), rig::registry());
    CHECK(catalog.domain == file.path().stem().string());
    CHECK_FALSE(catalog.entries.empty());
    CHECK(nlohmann::json::parse(catalog.graph).contains("nodes"));
    for (const auto& e : catalog.entries) {
      if (!e.from) continue;
      if (tk::has_step_ports(e.def)) CHECK(e.make_step() != nullptr);
      else CHECK(e.make() != nullptr);
    }
  }
  CHECK(seen >= 1);
}

TEST_CASE("starters: optional, in protocol shape, checked against the catalog") {
  const auto none = tk::load_descriptor(descriptor("import = [\"base\"]\n"));
  CHECK(nlohmann::json::parse(none.graph) ==
        nlohmann::json{{"nodes", nlohmann::json::array()}, {"edges", nlohmann::json::array()}});
  CHECK(none.station.empty());

  const auto some = tk::load_descriptor(descriptor(R"(
import = ["signal", "math", "rig"]
[graph]
nodes = [{ id = "g", type = "gain", params = { k = 2 }, pos = [0, 0], ports = { top = ["u"] } }, { id = "s", type = "sine" }]
edges = [{ from = ["s", "y"], to = ["g", "u"] }]
[station]
objects = [{ id = "cp", type = "slider", props = { x0 = 0.1 } }]
)"),
                                        rig::registry());
  const auto graph = nlohmann::json::parse(some.graph);
  CHECK(graph["nodes"][1]["params"] == nlohmann::json::object());  // filled in
  CHECK(graph["edges"][0]["to"] == nlohmann::json{"g", "u"});
  CHECK(graph["nodes"][0]["ports"]["top"] == nlohmann::json{"u"});  // the UI's, kept as given
  CHECK(nlohmann::json::parse(some.station)["objects"][0]["id"] == "cp");

  CHECK_THROWS_WITH(
      tk::load_descriptor(descriptor("import = [\"base\"]\n[graph]\nnodes = [{ id = \"x\", type = \"gian\" }]\n")),
      ContainsSubstring("graph.nodes[0]: no block type \"gian\""));
  CHECK_THROWS_WITH(tk::load_descriptor(descriptor(
                        "import = [\"base\"]\n[graph]\nedges = [{ from = [\"a\", \"y\"], to = [\"b\", \"u\"] }]\n")),
                    ContainsSubstring("no node \"a\""));
  CHECK_THROWS_WITH(
      tk::load_descriptor(descriptor(
          "import = [\"base\"]\n[graph]\nnodes = [{ id = \"x\", type = \"clock\", ports = { up = [\"t\"] } }]\n")),
      ContainsSubstring("graph.nodes[0].ports: unknown field \"up\""));
}

TEST_CASE("starter groups: subsystems nest, their parents checked") {
  const auto nested = tk::load_descriptor(descriptor(R"(
import = ["signal", "math"]
[graph]
nodes = [{ id = "s", type = "sine" }, { id = "g", type = "gain" }]
edges = [{ from = ["s", "y"], to = ["g", "u"] }]
groups = [{ id = "outer", kind = "subsystem", nodes = ["s"], ports = { left = ["g::y"] } },
          { id = "inner", kind = "subsystem", nodes = ["g"], parent = "outer" }]
)"));
  const auto graph = nlohmann::json::parse(nested.graph);
  CHECK(graph["groups"][1]["parent"] == "outer");
  CHECK(graph["groups"][0]["ports"]["left"][0] == "g::y");

  const auto bad = [](const std::string& groups) {
    return descriptor("import = [\"signal\"]\n[graph]\nnodes = [{ id = \"s\", type = \"sine\" }]\ngroups = " + groups +
                      "\n");
  };
  CHECK_THROWS_WITH(tk::load_descriptor(bad(R"([{ id = "a", kind = "subsystem", nodes = ["s"], parent = "nope" }])")),
                    ContainsSubstring("no group \"nope\" for its parent"));
  CHECK_THROWS_WITH(
      tk::load_descriptor(bad(
          R"([{ id = "a", kind = "subsystem", nodes = ["s"], parent = "b" }, { id = "b", kind = "subsystem", nodes = [], parent = "a" }])")),
      ContainsSubstring("is inside itself"));
  CHECK_THROWS_WITH(tk::load_descriptor(bad(R"([{ id = "a", kind = "box", nodes = ["s"] }])")),
                    ContainsSubstring("kind must be subsystem, story or visual"));
  // A story's released outputs: [node, port] of a block in the story; only stories release.
  CHECK_NOTHROW(tk::load_descriptor(bad(R"([{ id = "a", kind = "story", nodes = ["s"], release = [["s", "y"]] }])")));
  CHECK_THROWS_WITH(
      tk::load_descriptor(bad(R"([{ id = "a", kind = "subsystem", nodes = ["s"], release = [["s", "y"]] }])")),
      ContainsSubstring("only a story releases outputs"));
  CHECK_THROWS_WITH(tk::load_descriptor(bad(R"([{ id = "a", kind = "story", nodes = [], release = [["s", "y"]] }])")),
                    ContainsSubstring("which isn't in the story"));
  CHECK_THROWS_WITH(tk::load_descriptor(bad(R"([{ id = "a", kind = "story", nodes = ["s"], release = ["s.y"] }])")),
                    ContainsSubstring("release lists outputs as [node, port]"));
  // Exposed ports: { side, to = [node, port] } on a subsystem or story, wired or not.
  CHECK_NOTHROW(tk::load_descriptor(
      bad(R"([{ id = "a", kind = "subsystem", nodes = ["s"], expose = [{ side = "out", to = ["s", "y"] }] }])")));
  CHECK_THROWS_WITH(
      tk::load_descriptor(
          bad(R"([{ id = "a", kind = "visual", nodes = ["s"], expose = [{ side = "out", to = ["s", "y"] }] }])")),
      ContainsSubstring("only a subsystem or story exposes ports"));
  CHECK_THROWS_WITH(
      tk::load_descriptor(
          bad(R"([{ id = "a", kind = "subsystem", nodes = ["s"], expose = [{ side = "up", to = ["s", "y"] }] }])")),
      ContainsSubstring("side must be in or out"));
  CHECK_THROWS_WITH(
      tk::load_descriptor(
          bad(R"([{ id = "a", kind = "subsystem", nodes = ["s"], expose = [{ side = "in", to = ["nope", "u"] }] }])")),
      ContainsSubstring("no node \"nope\""));
}

TEST_CASE("import adds every template of a package; a customised entry wins") {
  const auto catalog = tk::load_descriptor(descriptor(R"(
import = ["math", "signal", "step"]

[[blocks]]
use = "math/gain"
defaults = { k = -1 }
)"),
                                           test_registry());
  // The domain's own package ("test": motor, bird) comes without being imported.
  // (signal's abstract parent, generator, isn't imported: it is only a parent)
  CHECK(catalog.entries.size() ==
        2 + tk::builtins().package("math").size() + tk::builtins().package("signal").size() - 1 +
            tk::builtins().package("step").size() + tk::builtins().package("group").size() +
            tk::builtins().package("continuous").size() + tk::builtins().package("discrete").size());
  CHECK(catalog.find("generator") == nullptr);
  CHECK(catalog.find("gain")->def.params.at(0).default_value == -1.0);  // not replaced by the import
  CHECK(catalog.find("sine") != nullptr);
  CHECK(catalog.find("when") != nullptr);
  CHECK(catalog.find("pid")->group == "continuous");  // built in (#126): with every catalog, as group's are
  CHECK(catalog.find("key") == nullptr);  // nor base
  CHECK(catalog.find("inport") != nullptr);  // a subsystem's In and Out come with every catalog
  CHECK(catalog.find("outport")->group == "group");
  CHECK(catalog.find("motor")->group == "test");
  CHECK(catalog.find("gain")->group == "math");
  CHECK(catalog.find("when")->group == "step");
  CHECK(tk::catalog_message(catalog).find(R"("group":"step")") != std::string::npos);

  CHECK_THROWS_WITH(tk::load_descriptor(descriptor("import = [\"bse\"]\n")),
                    Catch::Matchers::ContainsSubstring("no package \"bse\""));
}

TEST_CASE("a key param is text: its default and value reach the block") {
  const auto catalog = tk::load_descriptor(descriptor(R"(
[[blocks]]
use = "base/key"
type = "key-down"
defaults = { key = "ArrowDown" }
)"));
  const auto* e = catalog.find("key-down");
  CHECK(e->def.params.at(0).default_text == "ArrowDown");
  const auto msg = nlohmann::json::parse(tk::catalog_message(catalog));
  CHECK(msg["blocks"][0]["params"][0] == nlohmann::json{{"id", "key"}, {"type", "key"}, {"default", "ArrowDown"}});

  tk::KeySet keys{"ArrowDown"};
  const tk::Context ctx{.t = 0, .dt = 0.01, .keys_down = &keys};
  CHECK(tk::get_or(e->make()->step(ctx, {}), "pressed") == 1.0);                     // the default
  CHECK(tk::get_or(e->make({}, {{"key", "KeyA"}})->step(ctx, {}), "pressed") == 0.0);  // set in the UI
}

TEST_CASE("a template entry can be renamed, relabelled and given new defaults") {
  const auto catalog = tk::load_descriptor(descriptor(R"(
[[blocks]]
use = "math/gain"
type = "gain-theta"
label = "Gain θ"   # comments are fine
defaults = { k = 40 }
)"));
  const auto* e = catalog.find("gain-theta");
  REQUIRE(e);
  CHECK(e->def.label == "Gain θ");
  CHECK(e->from == tk::builtins().find("math/gain"));
  CHECK(e->def.params[0].id == "k");
  CHECK(e->def.params[0].default_value == 40);
  // The template itself is untouched.
  CHECK(tk::builtins().find("math/gain")->def.params[0].default_value == 1);
}

TEST_CASE("the same template can appear twice under different types") {
  const auto catalog = tk::load_descriptor(descriptor(R"(
[[blocks]]
use = "base/key"
type = "key-left"
defaults = { key = "ArrowLeft" }

[[blocks]]
use = "base/key"
type = "key-right"
defaults = { key = "ArrowRight" }
)"));
  REQUIRE(catalog.entries.size() == 2);
  CHECK(catalog.find("key-left")->def.params.at(0).default_text == "ArrowLeft");
  CHECK(catalog.find("key-right")->def.params.at(0).default_text == "ArrowRight");

  tk::KeySet keys{"ArrowRight"};
  tk::Context ctx{.t = 0, .dt = 0.01, .keys_down = &keys};
  CHECK(catalog.find("key-left")->make()->step(ctx, {}).at("pressed") == 0.0);
  CHECK(catalog.find("key-right")->make()->step(ctx, {}).at("pressed") == 1.0);
}

TEST_CASE("make() fills params the caller leaves out from the entry's defaults") {
  const auto catalog = tk::load_descriptor(descriptor(R"(
[[blocks]]
use = "math/gain"
defaults = { k = -2 }
)"));
  const auto* gain = catalog.find("gain");
  tk::Context ctx{.t = 0, .dt = 0.01};
  CHECK(gain->make()->step(ctx, {{"u", 3}}).at("y") == -6);
  CHECK(gain->make({{"k", 5}})->step(ctx, {{"u", 3}}).at("y") == 15);
}

TEST_CASE("a domain defines its blocks in code; its descriptor gets them without listing them") {
  const auto catalog = tk::load_descriptor("domain = \"test\"\n", test_registry());
  const auto* motor = catalog.find("motor");
  REQUIRE(motor);
  CHECK(motor->group == "test");
  CHECK(motor->from == test_registry().find("test/motor"));
  CHECK(tk::get_or(motor->make()->step({}, {{"force", 80}}), "x") == 50);  // its default max_force

  // Customised like any template: a new type, label and default.
  const auto custom = tk::load_descriptor(descriptor(R"(
[[blocks]]
use = "test/motor"
type = "winch"
defaults = { max_force = 10 }
)"),
                                          test_registry());
  CHECK(tk::get_or(custom.find("winch")->make()->step({}, {{"force", 80}}), "x") == 10);
  CHECK(custom.find("motor") != nullptr);  // renamed, so the default type stays too (as with imports)
  CHECK(custom.find("bird") != nullptr);

  // A descriptor never defines a block itself.
  CHECK_THROWS_WITH(tk::load_descriptor(descriptor("[[blocks]]\ntype = \"motor\"\nkind = \"source\"\n")),
                    ContainsSubstring("needs \"use\": a domain defines its own blocks in code"));
  CHECK_THROWS_WITH(tk::load_descriptor("domain = \"empty\"\n"), ContainsSubstring("the catalog is empty"));
}

TEST_CASE("[station] says how the Station page shows the station") {
  CHECK(tk::load_descriptor("domain = \"test\"\n", test_registry()).station_view == "scene");
  CHECK(tk::load_descriptor("domain = \"test\"\n", test_registry()).station_visible);
  CHECK(tk::load_descriptor("domain = \"test\"\n", test_registry()).station_orientation == "cube");
  const auto axes = tk::load_descriptor("domain = \"test\"\n[station]\norientation = \"axes\"\n", test_registry());
  CHECK(axes.station_orientation == "axes");
  CHECK_THROWS_WITH(tk::load_descriptor("domain = \"test\"\n[station]\norientation = \"triad\"\n", test_registry()),
                    ContainsSubstring("station.orientation"));
  CHECK_THROWS_WITH(
      tk::load_descriptor("domain = \"test\"\n[station]\nview = \"graph\"\norientation = \"axes\"\n", test_registry()),
      ContainsSubstring("station.orientation"));
  CHECK_THROWS_WITH(
      tk::load_descriptor("domain = \"test\"\n[station]\nview = \"web\"\npage = \"s.html\"\norientation = \"axes\"\n",
                          test_registry()),
      ContainsSubstring("station.orientation"));
  const auto hidden = tk::load_descriptor("domain = \"test\"\n[station]\nvisible = false\n", test_registry());
  CHECK_FALSE(hidden.station_visible);
  const auto graph = tk::load_descriptor("domain = \"test\"\n[station]\nview = \"graph\"\n", test_registry());
  CHECK(graph.station_view == "graph");
  CHECK(nlohmann::json::parse(graph.station)["objects"].empty());
  const auto web = tk::load_descriptor("domain = \"test\"\n[station]\nview = \"web\"\npage = \"station/index.html\"\n",
                                       test_registry());
  CHECK(web.station_page == "station/index.html");
  CHECK_THROWS_WITH(tk::load_descriptor("domain = \"test\"\n[station]\nview = \"web\"\n", test_registry()),
                    ContainsSubstring("needs a page"));
  CHECK_THROWS_WITH(
      tk::load_descriptor("domain = \"test\"\n[station]\nview = \"web\"\npage = \"../x.html\"\n", test_registry()),
      ContainsSubstring("inside the station's folder"));
  CHECK_THROWS_WITH(tk::load_descriptor("domain = \"test\"\n[station]\nview = \"vr\"\n", test_registry()),
                    ContainsSubstring("scene, graph or web"));
}

TEST_CASE("[board] is the default layout of the Board's grid") {
  CHECK(tk::load_descriptor("domain = \"test\"\n", test_registry()).board.empty());
  const auto catalog = tk::load_descriptor(R"(domain = "test"
[board]
columns = 6
instruments = [
  { block = "graph-theta", size = "large", at = [0, 0] },
  { block = "speed" },
  { block = "camera", size = "xlarge" },
  { block = "scope", span = [5, 4] },
]
)",
                                           test_registry());
  const auto msg = nlohmann::json::parse(tk::catalog_message(catalog));
  CHECK(msg["board"]["columns"] == 6);
  CHECK(msg["board"]["instruments"][0] == nlohmann::json{{"block", "graph-theta"}, {"size", "large"}, {"at", {0, 0}}});
  CHECK(msg["board"]["instruments"][2]["size"] == "xlarge");
  CHECK(msg["board"]["instruments"][1] == nlohmann::json{{"block", "speed"}});
  CHECK(msg["board"]["instruments"][3]["span"] == nlohmann::json{5, 4});
  CHECK_FALSE(nlohmann::json::parse(tk::catalog_message(tk::load_descriptor("domain = \"test\"\n", test_registry())))
                  .contains("board"));

  auto fails_with = [](const std::string& board, const std::string& text) {
    INFO(board);
    CHECK_THROWS_WITH(tk::load_descriptor("domain = \"test\"\n[board]\n" + board, test_registry()),
                      ContainsSubstring(text));
  };
  fails_with("columns = 0", "from 1 to 12");
  fails_with("rows = 3", "unknown field \"rows\"");
  fails_with("instruments = [{ size = \"large\" }]", "needs \"block\"");
  fails_with("instruments = [{ block = \"a\", size = \"huge\" }]", "compact, normal, large or xlarge");
  fails_with("instruments = [{ block = \"a\", at = [1] }]", "[column, row]");
  fails_with("instruments = [{ block = \"a\", at = [-1, 0] }]", "[column, row]");
  fails_with("instruments = [{ block = \"a\" }, { block = \"a\" }]", "placed twice");
  fails_with("instruments = [{ block = \"a\", span = [0, 2] }]", "[columns, rows]");
  fails_with("instruments = [{ block = \"a\", span = [2] }]", "[columns, rows]");
}

TEST_CASE("[board] decorations and tabs: sections, separators, labels, pages") {
  const auto catalog = tk::load_descriptor(R"(domain = "test"
[board]
columns = 6
tabs = ["Run", "Tuning"]
instruments = [{ block = "theta", size = "large", at = [0, 1], tab = "Run" }, { block = "gains", tab = "Tuning" }]
decorations = [
  { kind = "label", text = "Pendulum", at = [0, 0], span = [3, 1], style = "heading" },
  { kind = "section", text = "Controller", at = [3, 0], span = [3, 2] },
  { kind = "hline", at = [0, 3], span = 6 },
  { kind = "vline", at = [3, 0], span = 2, tab = "Tuning" },
  { kind = "label", text = "Notes", at = [0, 4] },
  { kind = "console", at = [0, 5], span = [6, 3] },
  { kind = "controls", at = [0, 8], span = [4, 3] },
]
)",
                                           test_registry());
  const auto d = nlohmann::json::parse(tk::catalog_message(catalog))["board"];
  CHECK(d["tabs"] == nlohmann::json::array({"Run", "Tuning"}));
  CHECK(d["instruments"][0]["tab"] == "Run");
  CHECK(d["decorations"].size() == 7);
  CHECK(d["decorations"][6] == nlohmann::json{{"kind", "controls"}, {"at", {0, 8}}, {"span", {4, 3}}});
  CHECK(d["decorations"][5] == nlohmann::json{{"kind", "console"}, {"at", {0, 5}}, {"span", {6, 3}}});
  CHECK(
      d["decorations"][0] ==
      nlohmann::json{{"kind", "label"}, {"at", {0, 0}}, {"span", {3, 1}}, {"text", "Pendulum"}, {"style", "heading"}});
  CHECK(d["decorations"][2] == nlohmann::json{{"kind", "hline"}, {"at", {0, 3}}, {"span", 6}});
  CHECK(d["decorations"][3]["tab"] == "Tuning");
  // A layout without them is as before: no tabs, no decorations.
  const auto plain = nlohmann::json::parse(
      tk::catalog_message(tk::load_descriptor("domain = \"test\"\n[board]\ncolumns = 4\n", test_registry())))["board"];
  CHECK_FALSE(plain.contains("tabs"));
  CHECK_FALSE(plain.contains("decorations"));

  auto fails_with = [](const std::string& board, const std::string& text) {
    INFO(board);
    CHECK_THROWS_WITH(
        tk::load_descriptor("domain = \"test\"\n[board]\ncolumns = 6\ntabs = [\"Run\"]\n" + board, test_registry()),
        ContainsSubstring(text));
  };
  fails_with("decorations = [{ kind = \"frame\", at = [0, 0] }]",
             "kind must be section, hline, vline, label, console, station or controls");
  fails_with("decorations = [{ kind = \"label\", text = \"x\" }]", "needs \"at\"");
  fails_with("decorations = [{ kind = \"label\", at = [0, 0] }]", "a label needs its text");
  fails_with("decorations = [{ kind = \"label\", text = \"x\", at = [6, 0] }]", "past the last of 6");
  fails_with("decorations = [{ kind = \"section\", at = [4, 0], span = [3, 2] }]", "spans past the last column");
  fails_with("decorations = [{ kind = \"hline\", at = [0, 0], span = 7 }]", "spans past the last column");
  fails_with("decorations = [{ kind = \"hline\", at = [0, 0] }]", "needs a span");
  fails_with("decorations = [{ kind = \"hline\", at = [0, 0], span = [2, 1] }]", "whole number of cells");
  fails_with("decorations = [{ kind = \"section\", at = [0, 0], span = 3 }]", "[columns, rows]");
  fails_with("decorations = [{ kind = \"hline\", at = [0, 0], span = 2, text = \"x\" }]", "has no text");
  fails_with("decorations = [{ kind = \"section\", at = [0, 0], span = [2, 2], style = \"note\" }]",
             "only a label has a style");
  fails_with("decorations = [{ kind = \"console\", at = [0, 0], text = \"x\" }]", "the console has no text");
  fails_with("decorations = [{ kind = \"controls\", at = [0, 0], text = \"x\" }]", "the controls tile has no text");
  fails_with("decorations = [{ kind = \"console\", at = [0, 0], span = 3 }]", "[columns, rows]");
  fails_with("decorations = [{ kind = \"station\", at = [0, 0], text = \"x\" }]", "the station has no text");
  fails_with("decorations = [{ kind = \"station\", at = [0, 0], span = 3 }]", "[columns, rows]");
  fails_with("decorations = [{ kind = \"label\", text = \"x\", at = [0, 0], style = \"big\" }]", "heading or note");
  fails_with("decorations = [{ kind = \"label\", text = \"x\", at = [0, 0], tab = \"Other\" }]",
             "tab must be one of board.tabs");
  fails_with("instruments = [{ block = \"a\", tab = \"Other\" }]", "tab must be one of board.tabs");
  fails_with("decorations = [{ kind = \"label\", text = \"x\", at = [0, 0], colour = \"red\" }]",
             "unknown field \"colour\"");
  CHECK_THROWS_WITH(tk::load_descriptor("domain = \"test\"\n[board]\ntabs = [\"a\", \"a\"]\n", test_registry()),
                    ContainsSubstring("is twice"));
  CHECK_THROWS_WITH(tk::load_descriptor("domain = \"test\"\n[board]\ninstruments = [{ block = \"a\", tab = \"x\" }]\n",
                                        test_registry()),
                    ContainsSubstring("(there are none)"));
}

TEST_CASE("a block's view: built-in for simple maths, inherited, overridden one key at a time") {
  const auto msg = [](const std::string& blocks) {
    return nlohmann::json::parse(tk::catalog_message(tk::load_descriptor(descriptor(blocks), test_registry())));
  };
  auto block = [](const nlohmann::json& m, const std::string& type) {
    for (const auto& b : m["blocks"])
      if (b["type"] == type) return b;
    FAIL("no block " << type);
    return nlohmann::json{};
  };
  // Simple maths blocks are compact plates by default…
  const auto base =
      msg("[[blocks]]\nuse = \"math/gain\"\n[[blocks]]\nuse = \"math/sum\"\n[[blocks]]\nuse = \"base/comment\"\n");
  CHECK(block(base, "gain")["view"]["compact"] == true);
  CHECK(block(base, "gain")["view"]["glyph"] == "gain");
  CHECK(block(base, "gain")["view"]["value"] == "{k}");
  CHECK(block(base, "gain")["view"].contains("icon"));
  CHECK(block(base, "sum")["view"]["compact"] == true);
  CHECK(block(base, "sum")["view"]["glyph"] == "plus");
  CHECK(block(base, "sum")["view"].contains("icon"));
  // …and a block with no view is the normal card: the key is absent.
  CHECK_FALSE(block(base, "comment").contains("view"));

  // A definition inherits its parent's view and overrides single keys of it.
  const auto child =
      msg("[[blocks]]\nuse = \"math/gain\"\ntype = \"half\"\ndefaults = { k = 0.5 }\nview = { glyph = \"plus\" }\n");
  CHECK(block(child, "half")["view"]["compact"] == true);
  CHECK(block(child, "half")["view"]["glyph"] == "plus");
  CHECK(block(child, "half")["view"]["value"] == "{k}");
  CHECK(block(child, "half")["view"]["icon"] == block(base, "gain")["view"]["icon"]);
  // compact = false turns a compact parent back into a card; the other keys stay.
  const auto card = msg("[[blocks]]\nuse = \"math/gain\"\nview = { compact = false }\n");
  CHECK(block(card, "gain")["view"]["compact"] == false);
  CHECK(block(card, "gain")["view"]["glyph"] == "gain");
  CHECK(block(card, "gain")["view"]["value"] == "{k}");
  CHECK(block(card, "gain")["view"]["icon"] == block(base, "gain")["view"]["icon"]);

  auto fails_with = [](const std::string& view, const std::string& text) {
    INFO(view);
    CHECK_THROWS_WITH(
        tk::load_descriptor(descriptor("[[blocks]]\nuse = \"math/gain\"\nview = " + view + "\n"), test_registry()),
        ContainsSubstring(text));
  };
  fails_with("{ symbol = \"x\" }", "unknown field \"symbol\"");
  fails_with("{ compact = \"yes\" }", "compact must be true or false");
  fails_with("{ glyph = 3 }", "glyph must be text");
}

TEST_CASE("catalog_message matches the protocol's catalog shape") {
  const auto catalog = tk::load_descriptor(descriptor(R"(
[[blocks]]
use = "math/threshold"
defaults = { level = 0.3 }
)"),
                                           test_registry());
  const auto msg = nlohmann::json::parse(tk::catalog_message(catalog));
  CHECK(msg["type"] == "catalog");
  // The domain's own blocks come first, then each toolkit package.
  CHECK(msg["blocks"][0]["type"] == "motor");
  CHECK(msg["blocks"][1]["kind"] == "probe");
  CHECK(msg["blocks"][1]["group"] == "test");
  CHECK(msg["blocks"][1]["params"] == nlohmann::json::array());
  // (the built-in continuous blocks come with every catalog: find it by its type)
  const auto& threshold =
      *std::ranges::find_if(msg["blocks"], [](const nlohmann::json& b) { return b["type"] == "threshold"; });
  CHECK(threshold["type"] == "threshold");
  CHECK(threshold["group"] == "math");
  CHECK(threshold["kind"] == "function");
  CHECK(threshold["inputs"][0] == nlohmann::json{{"id", "u"}, {"type", "signal"}, {"broadcast", true}});  // elementwise
  CHECK(threshold["params"][0] == nlohmann::json{{"id", "level"}, {"type", "number"}, {"default", 0.3}});
}

TEST_CASE("descriptor mistakes are reported with where they are") {
  auto fails_with = [](const std::string& blocks, const std::string& text) {
    INFO(blocks);
    CHECK_THROWS_WITH(tk::load_descriptor(descriptor(blocks)), ContainsSubstring(text));
  };
  fails_with("import = [\"opencv\"]", R"(import: no package "opencv" (known: )");
  fails_with("[[blocks]]\nuse = \"math/gainn\"", R"(blocks[0] (math/gainn): no template "math/gainn" (known: )");
  fails_with("[[blocks]]\nuse = \"math/gain\"\ndefaults = { kq = 1 }", R"(math/gain has no param "kq")");
  fails_with("[[blocks]]\nuse = \"math/gain\"\nconfig = { key = \"x\" }", R"(math/gain has no config "key")");
  fails_with("[[blocks]]\nuse = \"math/sum\"\n[[blocks]]\nuse = \"math/sum\"",
             R"(blocks[1] (math/sum): duplicate type "sum")");
  fails_with("[[blocks]]\nuse = \"math/sum\"\nlable = \"Add\"", R"(unknown field "lable")");
  fails_with("[[blocks]]\ntype = \"motor\"", R"(blocks[0] (motor): needs "use")");
  fails_with("[[blocks]]\nuse = \"math/sum\"\nadded = 2026-11-02", "line 4: dates and times");
  CHECK_THROWS_WITH(tk::load_descriptor("domain = \"x\"\n[[blocks]\n"), ContainsSubstring("not valid TOML: line 2"));
  CHECK_THROWS_AS(tk::load_descriptor_file("/no/such/descriptor.toml"), tk::DescriptorError);
}

TEST_CASE("an enum param: one of its options, in the catalog with them") {
  const auto catalog = tk::load_descriptor(descriptor(R"toml(
[[blocks]]
use = "signal/generator"
type = "pick"
params = { which = { default = "b", type = "enum", options = ["a", "b", "c"] } }
config = { f = "which * 10" }
)toml"));
  const auto msg = nlohmann::json::parse(tk::catalog_message(catalog));
  CHECK(msg["blocks"][0]["params"][0] ==
        nlohmann::json{{"id", "which"}, {"type", "enum"}, {"default", "b"}, {"options", {"a", "b", "c"}}});
  CHECK(tk::get_or(catalog.find("pick")->make()->step({}, {{"t", 0.0}}), "y") == 10.0);  // b is index 1
  CHECK(tk::get_or(catalog.find("pick")->make({}, {{"which", "c"}})->step({}, {{"t", 0.0}}), "y") == 20.0);
  CHECK_THROWS_WITH(
      tk::load_descriptor(descriptor("[[blocks]]\nuse = \"signal/ease\"\ndefaults = { shape = \"wobbly\" }\n")),
      ContainsSubstring("must be one of its options"));
}

TEST_CASE("a boolean param is a number to the block and true or false in the catalog") {
  const auto catalog =
      tk::load_descriptor(descriptor("[[blocks]]\nuse = \"base/boolean\"\ndefaults = { value = false }\n"));
  const auto msg = nlohmann::json::parse(tk::catalog_message(catalog));
  CHECK(msg["blocks"][0]["params"][0] == nlohmann::json{{"id", "value"}, {"type", "boolean"}, {"default", false}});
  CHECK(tk::get_or(catalog.find("boolean")->make()->step({}, {}), "y") == 0.0);
}

TEST_CASE("a matrix param is typed matrix and validates default syntax") {
  const auto catalog = tk::load_descriptor(
      descriptor("[[blocks]]\nuse = \"math/matrix_constant\"\ndefaults = { values = \"1 2; 3 4\" }\n"));
  const auto msg = nlohmann::json::parse(tk::catalog_message(catalog));
  CHECK(msg["blocks"][0]["params"][0] == nlohmann::json{{"id", "values"}, {"type", "matrix"}, {"default", "1 2; 3 4"}});
  CHECK_THROWS_WITH(tk::load_descriptor(
                        descriptor("[[blocks]]\nuse = \"math/matrix_constant\"\ndefaults = { values = \"1 2; 3\" }\n")),
                    ContainsSubstring("row 1 has 1 columns, expected 2"));
}

TEST_CASE("a descriptor defines a block on a C++ parent: new params and its expression") {
  const auto catalog = tk::load_descriptor(descriptor(R"toml(
[[blocks]]
use = "signal/generator"
type = "wobble"
label = "Wobble"
params = { size = 2, fast = true }
config = { f = "size * sin((fast ? 4 : 1) * t)" }
)toml"));
  const auto* wobble = catalog.find("wobble");
  REQUIRE(wobble != nullptr);
  CHECK(wobble->group == "test");  // a definition of the domain's own
  CHECK(wobble->def.params.at(1).type == "boolean");
  CHECK(tk::get_or(wobble->make()->step({.t = 0}, {{"t", 0.0}}), "y") == 0.0);
  CHECK_THROWS_WITH(tk::load_descriptor(descriptor(
                        "[[blocks]]\nuse = \"signal/generator\"\ntype = \"bad\"\nconfig = { f = \"sin(q)\" }\n")),
                    ContainsSubstring("f: at 5: unknown name \"q\""));
  CHECK_THROWS_WITH(tk::load_descriptor(descriptor("[[blocks]]\nuse = \"math/gain\"\nparams = { j = 1 }\n")),
                    ContainsSubstring("takes no new params"));
}

TEST_CASE("blocks and objects carry a one-line description to the catalog") {
  const auto catalog = tk::load_descriptor(descriptor(R"(
import = ["signal"]
[[blocks]]
use = "math/gain"
type = "double"
description = "Twice its input."
defaults = { k = 2 }
)"));
  const auto msg = nlohmann::json::parse(tk::catalog_message(catalog));
  auto find = [&](const std::string& type) {
    for (const auto& b : msg["blocks"])
      if (b["type"] == type) return b;
    return nlohmann::json();
  };
  CHECK(find("sine")["description"] == "A smooth wave: amplitude, frequency, phase.");  // from TOML
  CHECK(find("double")["description"] == "Twice its input.");  // the descriptor's own
}

TEST_CASE("built-in templates carry their own descriptions") {
  std::vector<std::string> missing;
  for (const auto* entry : tk::builtins().all())
    if (!entry->abstract && entry->def.description.empty()) missing.push_back(entry->name);
  CHECK(missing.empty());
}

TEST_CASE("toolkits list, requirements detection, and installer lifecycle") {
  namespace fs = std::filesystem;
  const fs::path tmp = fs::temp_directory_path() / "paperboat_toolkit_installer_test";
  std::error_code ec;
  fs::remove_all(tmp, ec);
  const fs::path root = tmp / "repo";
  const fs::path station_dir = tmp / "station";
  const fs::path remote = tmp / "remote-opencv";
  fs::create_directories(root / "engine" / "toolkit");
  fs::create_directories(station_dir);
  fs::create_directories(remote);

  // the optional toolkits are what paperboat lists (#132, pb#256), never the engine's own; `base` is built in
  const fs::path listing = tmp / "listing";
  const stand_in::UsePaperboat restored("/bin/false");
  const auto list_as = [&](const std::string& tables) {
    setenv("PAPERBOAT_BIN", stand_in::paperboat(listing, tables).c_str(), 1);
  };
  const std::string opencv = "[[toolkits]]\nname = \"opencv\"\nkind = \"optional\"\nrepo = \"" + remote.string() +
                             "\"\ndescription = \"OpenCV toolkit\"\nblocks = [\"gray\", \"canny\"]\n";
  list_as(opencv);
  {
    std::ofstream out(station_dir / "toolkit_requirements.toml");
    out << "toolkits = [\"opencv\"]\n";
  }
  {
    std::ofstream out(remote / "toolkit.toml");
    out << "name = \"opencv\"\nregister = [\"register_opencv\"]\n";
  }
  REQUIRE(std::system(("git -C '" + remote.string() + "' init -q && git -C '" + remote.string() +
                       "' config user.email test@example.com && git -C '" + remote.string() +
                       "' config user.name test && git -C '" + remote.string() + "' add toolkit.toml && git -C '" +
                       remote.string() + "' commit -qm init")
                          .c_str()) == 0);

  auto list = tk::list_toolkits(root, station_dir);
  REQUIRE(list.size() == 2);
  CHECK(list[0].name == "builtin");
  CHECK(list[0].builtin);
  CHECK(list[0].installed);
  CHECK(list[1].name == "opencv");
  CHECK_FALSE(list[1].installed);
  CHECK(list[1].required);
  CHECK(nlohmann::json::parse(tk::toolkits_json(list))[1]["blocks"] == nlohmann::json{"gray", "canny"});

  std::vector<std::string> logs;
  auto logger = [&](std::string_view, std::string_view text) { logs.emplace_back(text); };

  const auto installed =
      tk::install_toolkit("opencv", "dev", root, {.source_dir = {}, .build_dir = {}, .skip_rebuild = true}, logger);
  // On failure, say why: the installer's message and what it logged.
  std::string logged;
  for (const auto& line : logs) logged += line + "\n";
  INFO(installed.message << "\n" << logged);
  CHECK(installed.ok);
  CHECK(fs::is_regular_file(root / "engine" / "toolkit" / "opencv" / "toolkit.toml"));
  CHECK(tk::list_toolkits(root, station_dir)[1].installed);

  const auto removed =
      tk::uninstall_toolkit("opencv", root, {.source_dir = {}, .build_dir = {}, .skip_rebuild = true}, logger);
  CHECK(removed.ok);
  CHECK_FALSE(fs::exists(root / "engine" / "toolkit" / "opencv"));
  CHECK_FALSE(tk::list_toolkits(root, station_dir)[1].installed);
  CHECK_FALSE(logs.empty());

  // A release from the listed repo installs only at the commit the list pins for its tag (#170)
  {
    REQUIRE(std::system(("git -C '" + remote.string() + "' tag v0.1.0 && git -C '" + remote.string() + "' tag v0.2.0")
                            .c_str()) == 0);
    const std::string url = "file://" + remote.string();
    std::string head;
    REQUIRE(tk::run_command({"git", "-C", remote.string(), "rev-parse", "HEAD"}, {}, {}, nullptr, &head) == 0);
    head = head.substr(0, 40);
    const auto pinning = [&](const std::string& pin) {
      list_as("[[toolkits]]\nname = \"opencv\"\nkind = \"optional\"\nrepo = \"" + url +
              "\"\n[toolkits.commits]\n\"v0.1.0\" = \"" + pin + "\"\n");
    };
    const tk::HostBuild host{.source_dir = {}, .build_dir = {}, .skip_rebuild = true};
    pinning(std::string(40, '0'));
    const auto moved = tk::install_toolkit("opencv", "0.1.0", root, host, logger);
    CHECK_FALSE(moved.ok);
    CHECK_THAT(moved.message, ContainsSubstring("the tag moved"));
    CHECK_FALSE(fs::exists(root / "engine" / "toolkit" / "opencv"));

    pinning(head);
    const auto unpinned = tk::install_toolkit("opencv", "0.2.0", root, host, logger);
    CHECK_FALSE(unpinned.ok);
    CHECK_THAT(unpinned.message, ContainsSubstring("isn't in Paperboat's package index"));
    CHECK(tk::list_releases(tk::list_toolkits(root, station_dir)[1]) == std::vector<std::string>{"0.1.0"});
    const auto pinned = tk::install_toolkit("opencv", "", root, host, logger);  // the newest pinned release
    INFO(pinned.message);
    CHECK(pinned.ok);
    CHECK(tk::uninstall_toolkit("opencv", root, host, logger).ok);

    // the pinned tag gone: a default install refuses, never main; only an explicit dev install takes main
    REQUIRE(std::system(("git -C '" + remote.string() + "' tag -d v0.1.0 >/dev/null").c_str()) == 0);
    const auto gone = tk::install_toolkit("opencv", "", root, host, logger);
    CHECK_FALSE(gone.ok);
    CHECK_THAT(gone.message, ContainsSubstring("no pinned release"));
    CHECK_FALSE(fs::exists(root / "engine" / "toolkit" / "opencv"));
    CHECK(tk::install_toolkit("opencv", "dev", root, host, logger).ok);
    CHECK(tk::uninstall_toolkit("opencv", root, host, logger).ok);
    list_as(opencv);
  }

  // An explicit local folder installs without git or the manifest's suggested repo.
  const fs::path local = tmp / "local-opencv";
  fs::create_directories(local / "engine" / "toolkit" / "opencv");
  {
    std::ofstream out(local / "engine" / "toolkit" / "opencv" / "toolkit.toml");
    out << "name = \"opencv\"\n";
  }
  const auto local_installed = tk::install_toolkit(
      "opencv", "local", root, {.source_dir = {}, .build_dir = {}, .skip_rebuild = true}, logger, local.string());
  CHECK(local_installed.ok);
  CHECK(fs::is_regular_file(root / "engine" / "toolkit" / "opencv" / "toolkit.toml"));
  // From a package (paperboat#362, QA's N2): `paperboat package install` gives the version the toolkit has there in
  // PAPERBOAT_ADDON_VERSION, and a folder install with none asked keeps it, not "local" (the Toolkits dialog said
  // "local → 0.3.0"); its ref is still the folder's. Without it, or with something that isn't a version, "local".
  const auto marker = [&] {
    return nlohmann::json::parse(std::ifstream(root / "engine" / "toolkit" / "opencv" / ".paperboat-toolkit.json"));
  };
  const tk::HostBuild no_build{.source_dir = {}, .build_dir = {}, .skip_rebuild = true};
  CHECK(marker()["version"] == "local");
  setenv("PAPERBOAT_ADDON_VERSION", "0.3.0", 1);
  REQUIRE(tk::install_toolkit("opencv", "", root, no_build, logger, local.string()).ok);
  CHECK(marker()["version"] == "0.3.0");
  CHECK(marker()["ref"] == "local");
  CHECK(tk::list_toolkits(root, station_dir)[1].version == "0.3.0");
  // never "outdated", even below the newest release: `simplicial update` would put a release from git over the
  // package's toolkit, which its package updates
  setenv("PAPERBOAT_ADDON_VERSION", "0.0.1", 1);
  REQUIRE(tk::install_toolkit("opencv", "", root, no_build, logger, local.string()).ok);
  CHECK(marker()["version"] == "0.0.1");
  CHECK_FALSE(tk::toolkit_outdated(tk::list_toolkits(root, station_dir)[1], root));
  REQUIRE(tk::install_toolkit("opencv", "0.2.0", root, no_build, logger, local.string()).ok);
  CHECK(marker()["version"] == "0.2.0");  // a version asked wins
  setenv("PAPERBOAT_ADDON_VERSION", "0.3.0; rm -rf", 1);
  REQUIRE(tk::install_toolkit("opencv", "", root, no_build, logger, local.string()).ok);
  CHECK(marker()["version"] == "local");
  unsetenv("PAPERBOAT_ADDON_VERSION");
  REQUIRE(tk::install_toolkit("opencv", "", root, no_build, logger, local.string()).ok);
  CHECK(marker()["version"] == "local");

  // A catalog entry without a source cannot install by itself: the user must pass one.
  const fs::path no_repo_root = tmp / "no-repo";
  fs::create_directories(no_repo_root / "engine" / "toolkit");
  list_as("[[toolkits]]\nname = \"optimization\"\n");
  const auto no_source = tk::install_toolkit("optimization", "dev", no_repo_root,
                                             {.source_dir = {}, .build_dir = {}, .skip_rebuild = true}, logger);
  CHECK_FALSE(no_source.ok);
  CHECK(no_source.message.find("no source") != std::string::npos);

  // No list from paperboat: the built-in toolkit and those installed here, and an install says why, not just "unknown"
  setenv("PAPERBOAT_BIN", "/bin/false", 1);
  CHECK(tk::list_toolkits(no_repo_root, station_dir).size() == 1);
  const auto unlisted = tk::list_toolkits(root, station_dir);
  REQUIRE(unlisted.size() == 2);
  CHECK(unlisted[1].name == "opencv");
  CHECK(unlisted[1].installed);
  CHECK(unlisted[1].required);
  // ...and the built-in packages a station imports are never toolkits to install
  std::ofstream(station_dir / "descriptor.toml") << "import = [\"base\", \"signal\"]\n";
  CHECK(tk::load_toolkit_requirements(station_dir, tk::list_toolkits(root, station_dir)) ==
        std::vector<std::string>{"opencv"});
  CHECK(tk::install_toolkit("opencv", "dev", root, {.source_dir = {}, .build_dir = {}, .skip_rebuild = true}, logger)
            .message == tk::kNoToolkitList);
  CHECK(tk::uninstall_toolkit("opencv", root, {.source_dir = {}, .build_dir = {}, .skip_rebuild = true}, logger).ok);
  CHECK(tk::list_toolkits(root, station_dir).size() == 1);

  fs::remove_all(tmp, ec);
}

TEST_CASE("parse_release_tags sorts semver tags newest first") {
  const std::string mock_tags = R"(
f97ce82222540c918b12ecbdc9eb7b8bf25c1bcc	refs/tags/v0.1.0
1234567890abcdef1234567890abcdef12345678	refs/tags/0.3.0
abcdef1234567890abcdef1234567890abcdef12	refs/tags/v0.10.0
deadbeefdeadbeefdeadbeefdeadbeefdeadbeef	refs/tags/v0.2.0
beefdeadbeefdeadbeefdeadbeefdeadbeefdead	refs/tags/nightly
cafebabecafebabecafebabecafebabecafebabe	refs/tags/v1.0.0-rc1
)";
  const auto tags = tk::parse_release_tags(mock_tags);
  REQUIRE(tags.size() == 4);
  CHECK(tags[0] == "0.10.0");
  CHECK(tags[1] == "0.3.0");
  CHECK(tags[2] == "0.2.0");
  CHECK(tags[3] == "0.1.0");
}

TEST_CASE("parse_release_tags orders prereleases by SemVer precedence when asked") {
  const std::string mock_tags = R"(
a	refs/tags/v0.1.0
b	refs/tags/v0.1.0-alpha.2
c	refs/tags/v0.1.0-alpha.10
d	refs/tags/v0.1.0-alpha
e	refs/tags/v0.1.0-beta.1
f	refs/tags/v0.1.0-rc.1^{}
g	refs/tags/v0.1.1-alpha.1
h	refs/tags/v0.0.9
i	refs/tags/v0.1.0+build.5
)";
  CHECK(tk::parse_release_tags(mock_tags) == std::vector<std::string>{"0.1.0", "0.0.9"});
  CHECK(tk::parse_release_tags(mock_tags, true) == std::vector<std::string>{"0.1.1-alpha.1", "0.1.0", "0.1.0-rc.1",
                                                                            "0.1.0-beta.1", "0.1.0-alpha.10",
                                                                            "0.1.0-alpha.2", "0.1.0-alpha", "0.0.9"});
  CHECK(*tk::parse_version("0.1.0-alpha.2") < *tk::parse_version("0.1.0"));
  CHECK(*tk::parse_version("v0.1.0-1") < *tk::parse_version("0.1.0-alpha"));  // numeric before alphanumeric
  CHECK_FALSE(tk::parse_version("0.1"));
  CHECK_FALSE(tk::parse_version("0.1.0-"));
  CHECK_FALSE(tk::parse_version("0.1.0-a..b"));
}

TEST_CASE("a version range is the leading numbers of a version, prereleases included") {
  CHECK(tk::version_in_range("0.1.0-alpha.2", "0.1"));
  CHECK(tk::version_in_range("0.1.7", "0.1"));
  CHECK(tk::version_in_range("v0.1.7", "0"));
  CHECK(tk::version_in_range("0.1.2-rc.1", "0.1.2"));
  CHECK_FALSE(tk::version_in_range("0.2.0", "0.1"));
  CHECK_FALSE(tk::version_in_range("1.1.0", "0.1"));
  CHECK_FALSE(tk::version_in_range("dev", "0.1"));
  CHECK(tk::valid_version_range("0.1"));
  CHECK_FALSE(tk::valid_version_range("0.1.x"));
  CHECK_FALSE(tk::valid_version_range(""));
}

TEST_CASE("optional imports in descriptor ignore missing packages and clean starters") {
  const std::string toml = R"(
domain = "test"
import = ["optional_pkg", "signal"]

[graph]
nodes = [
  { id = "sine-1", type = "sine", pos = [0, 0] },
  { id = "missing-1", type = "non_existent_block", pos = [100, 0] }
]
edges = [
  { from = ["sine-1", "y"], to = ["missing-1", "in"] }
]

[station]
objects = [
  { id = "obj-1", type = "non_existent_object" }
]
)";

  // Without optional_imports, it throws
  CHECK_THROWS_AS(tk::load_descriptor(toml, test_registry()), tk::DescriptorError);

  // With optional_imports, it succeeds and keeps nodes and objects even if types are not in catalog
  const auto cat = tk::load_descriptor(toml, test_registry(), {.optional_imports = {"optional_pkg"}});
  CHECK(cat.missing_imports.size() == 1);
  CHECK(cat.missing_imports[0] == "optional_pkg");

  const auto graph = nlohmann::json::parse(cat.graph);
  REQUIRE(graph["nodes"].size() == 2);
  CHECK(graph["nodes"][0]["id"] == "sine-1");
  CHECK(graph["nodes"][1]["id"] == "missing-1");
  CHECK(graph["edges"].size() == 1);

  const auto station = nlohmann::json::parse(cat.station);
  REQUIRE(station["objects"].size() == 1);
  CHECK(station["objects"][0]["id"] == "obj-1");
}

TEST_CASE("view.icon and top-level connectors pass through C++ registry and TOML to catalog") {
  tk::Registry reg = test_registry();
  reg.add_connector("test", "RealInput",
                    nlohmann::json{{"kind", "input"}, {"handle", "triangle"}, {"size", 8}, {"weight", 1.2}});

  const std::string toml = R"toml(
domain = "test"
import = ["math"]

[connectors.Pin]
kind = "acausal"
handle = "square"
size = 8
weight = 1.2
potential = [{ id = "v", unit = "V" }]
flow = [{ id = "i", unit = "A" }]

[[blocks]]
use = "math/gain"
type = "resistor_gain"
view = { compact = true, icon = { g = [{ t = "rect", x = 15, y = 35, w = 70, h = 30, stroke = "ink", fill = "raised" }], ports = [{ id = "u", class = "RealInput", side = "left", at = 50 }] } }
)toml";

  const auto cat = tk::load_descriptor(toml, reg);
  const auto msg = nlohmann::json::parse(tk::catalog_message(cat));

  REQUIRE(msg.contains("connectors"));
  CHECK(msg["connectors"]["RealInput"]["handle"] == "triangle");
  CHECK(msg["connectors"]["Pin"]["handle"] == "square");
  CHECK(msg["connectors"]["Pin"]["flow"][0]["id"] == "i");

  nlohmann::json found;
  for (const auto& b : msg["blocks"]) {
    if (b["type"] == "resistor_gain") found = b;
  }
  REQUIRE_FALSE(found.is_null());
  CHECK(found["view"]["compact"] == true);
  CHECK(found["view"]["glyph"] == "gain");  // inherited from math/gain via overridden_by
  CHECK(found["view"]["icon"]["g"][0]["t"] == "rect");
  CHECK(found["view"]["icon"]["ports"][0]["class"] == "RealInput");

  CHECK_THROWS_WITH(
      tk::load_descriptor(descriptor("[[blocks]]\nuse = \"math/gain\"\nview = { icon = \"svg\" }\n"), reg),
      ContainsSubstring("icon must be a table"));
}

TEST_CASE(
    "the built-in continuous blocks win over a toolkit's of the same type, whatever the import order, and say so (#126)") {
  // A toolkit as the control toolkit was: its own integrator.
  tk::Registry registry = tk::builtins();
  tk::Template theirs;
  theirs.name = "control/integrator";
  theirs.def = {.type = "integrator", .label = "Their integrator", .inputs = {{"u"}}, .outputs = {{"y"}}};
  theirs.make = [](const tk::Values&, const tk::Config&) -> std::unique_ptr<tk::Block> { return nullptr; };
  registry.add(std::move(theirs));
  for (const std::string imports : {R"(["control", "math"])", R"(["math", "control", "continuous"])"}) {
    std::stringstream said;
    auto* was = std::cerr.rdbuf(said.rdbuf());
    const auto catalog = tk::load_descriptor("domain = \"x\"\nimport = " + imports + "\n", registry);
    std::cerr.rdbuf(was);
    INFO(imports);
    REQUIRE(catalog.find("integrator") != nullptr);
    CHECK(catalog.find("integrator")->group == "continuous");
    CHECK(catalog.find("integrator")->def.label == "Integrator");
    CHECK(said.str() == "control's integrator is built in now: the engine's is used (control/integrator is skipped)\n");
  }
}
