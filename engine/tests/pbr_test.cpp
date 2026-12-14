// paperboat::pbr against paperboat's conformance fixtures (docs/pbr/conformance/README.md there): every read/ case
// reads to its expected values (each double by its bits), every write/ case writes each part's exact bytes.
//
// They are the copy in engine/tests/pbr, the fixtures at the paperboat commit in its PIN (CI checks the copy is that
// commit's); PBR_FIXTURES in the environment names another folder of them.
#include <paperboat/pbr/pbr.hpp>
#include <paperboat/pbr/results.hpp>

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <random>

#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

namespace fs = std::filesystem;
namespace pbr = paperboat::pbr;
using json = nlohmann::json;
using ojson = nlohmann::ordered_json;

namespace {

fs::path fixtures() {
  if (const char* env = std::getenv("PBR_FIXTURES"); env && *env) return env;
  return PBR_FIXTURES;
}

std::string bits(double x) {
  char b[17];
  std::snprintf(b, sizeof b, "%016llx", static_cast<unsigned long long>(std::bit_cast<std::uint64_t>(x)));
  return b;
}

double from_bits(const std::string& hex) { return std::bit_cast<double>(std::stoull(hex, nullptr, 16)); }

std::string slurp(const fs::path& p) {
  std::ifstream f(p, std::ios::binary);
  return {std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>()};
}

template <typename J>
J read_json(const fs::path& p) {
  return J::parse(slurp(p));
}

// A manifest's values in the fixtures' JSON form: a double as its bits, a date and time as its text.
json as_json(const pbr::Value& v) {
  switch (v.type()) {
    case pbr::Value::Type::boolean: return v.as_bool();
    case pbr::Value::Type::integer: return v.as_int();
    case pbr::Value::Type::floating: return {{"f64", bits(v.as_double())}};
    case pbr::Value::Type::string: return v.as_string();
    case pbr::Value::Type::datetime: return {{"datetime", v.as_string()}};
    case pbr::Value::Type::array: {
      json a = json::array();
      for (const auto& x : v.items()) a.push_back(as_json(x));
      return a;
    }
    case pbr::Value::Type::table: {
      json o = json::object();
      for (std::size_t i = 0; i < v.size(); ++i) o[v.keys()[i]] = as_json(v.items()[i]);
      return o;
    }
  }
  return nullptr;
}

// The fixtures' JSON form to the values a caller gives, a table's keys in their order.
pbr::Value from_json(const ojson& j) {
  if (j.is_object()) {
    if (j.size() == 1 && j.contains("f64")) return from_bits(j["f64"].get<std::string>());
    if (j.size() == 1 && j.contains("datetime")) return pbr::Value::datetime(j["datetime"].get<std::string>());
    pbr::Value t;
    for (const auto& [k, x] : j.items()) t.set(k, from_json(x));
    return t;
  }
  if (j.is_array()) {
    pbr::Value a = pbr::Value::array();
    for (const auto& x : j) a.push_back(from_json(x));
    return a;
  }
  if (j.is_boolean()) return j.get<bool>();
  if (j.is_number_integer()) return j.get<std::int64_t>();
  if (j.is_string()) return j.get<std::string>();
  FAIL("a JSON value with no TOML form: " << j.dump());
  return {};
}

// A decoded cell in the fixtures' form: a double as its bits, an i64 as its digits.
json cell_json(const pbr::Datum& d) {
  if (const auto* x = std::get_if<double>(&d)) return bits(*x);
  if (const auto* i = std::get_if<std::int64_t>(&d)) return std::to_string(*i);
  if (const auto* b = std::get_if<bool>(&d)) return *b;
  if (const auto* s = std::get_if<std::string>(&d)) return *s;
  return nullptr;
}

json opt(const std::optional<std::string>& s) { return s ? json(*s) : json(nullptr); }
json opt_bits(const std::optional<double>& x) { return x ? json(bits(*x)) : json(nullptr); }

std::map<std::string, std::string> files_of(const fs::path& folder) {
  std::map<std::string, std::string> found;
  for (const auto& e : fs::recursive_directory_iterator(folder))
    if (e.is_regular_file()) {
      const auto rel = fs::relative(e.path(), folder).generic_u8string();
      found[std::string(rel.begin(), rel.end())] = slurp(e.path());
    }
  return found;
}

std::vector<std::pair<std::string, fs::path>> cases(const std::string& kind) {
  std::vector<std::pair<std::string, fs::path>> out;
  const fs::path root = fixtures() / kind;
  std::vector<fs::path> groups;
  for (const auto& e : fs::directory_iterator(root))
    if (e.is_directory()) groups.push_back(e.path());
  std::sort(groups.begin(), groups.end());
  for (const auto& g : groups) {
    if (fs::exists(g / "input.json") || fs::exists(g / "expected.json")) {
      out.emplace_back(g.filename().string(), g);
      continue;
    }
    std::vector<fs::path> inner;
    for (const auto& e : fs::directory_iterator(g))
      if (e.is_directory()) inner.push_back(e.path());
    std::sort(inner.begin(), inner.end());
    for (const auto& c : inner) out.emplace_back(g.filename().string() + "/" + c.filename().string(), c);
  }
  return out;
}

class StringStream : public pbr::Stream {
 public:
  explicit StringStream(std::string s) : s_(std::move(s)) {}
  std::size_t read(char* out, std::size_t n) override {
    n = std::min(n, s_.size() - pos_);
    std::copy_n(s_.data() + pos_, n, out);
    pos_ += n;
    return n;
  }

 private:
  std::string s_;
  std::size_t pos_ = 0;
};

struct TempDir {
  fs::path path;
  TempDir() {
    std::random_device rd;
    path = fs::temp_directory_path() / ("pbr-test-" + std::to_string(rd()));
    fs::create_directories(path);
  }
  ~TempDir() {
    std::error_code ec;
    fs::remove_all(path, ec);
  }
};

std::string base64(const std::string& in) {
  static const std::string chars = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string out;
  int val = 0, bits_ = -8;
  for (const char c : in) {
    const auto p = chars.find(c);
    if (p == std::string::npos) continue;
    val = (val << 6) + static_cast<int>(p);
    bits_ += 6;
    if (bits_ >= 0) {
      out += static_cast<char>((val >> bits_) & 0xFF);
      bits_ -= 8;
    }
  }
  return out;
}

std::string opens_word(pbr::Opens o) { return o == pbr::Opens::kind ? "kind" : "container"; }

std::vector<std::string> sorted(std::vector<std::string> v) {
  std::sort(v.begin(), v.end());
  return v;
}

std::vector<std::string> sorted(const json& j) {
  std::vector<std::string> v;
  for (const auto& x : j) v.push_back(x.get<std::string>());
  return sorted(v);
}

void same_cells(const std::vector<pbr::Datum>& got, const json& want, const std::string& where) {
  INFO(where);
  REQUIRE(got.size() == want.size());
  for (std::size_t i = 0; i < got.size(); ++i) {
    INFO("row " << i);
    if (const auto* x = std::get_if<double>(&got[i]); x && std::isnan(*x)) {
      CHECK((want[i].is_string() && std::isnan(from_bits(want[i].get<std::string>()))));  // any NaN for NaN
    } else {
      CHECK(cell_json(got[i]) == want[i]);
    }
  }
}

void check_read(const fs::path& path, const json& expected, const ojson& ordered) {
  if (expected["opens"] == false) {
    try {
      (void)pbr::Container::open(path);
      FAIL("opened; expected refused: " << expected["refusal"]);
    } catch (const pbr::Refused& e) {
      INFO(e.what());
      CHECK(e.reason == expected["refusal"].get<std::string>());
      if (expected.contains("needs")) CHECK(e.needs == expected["needs"].get<std::string>());
    }
    return;
  }
  {
    const auto c = pbr::Container::open(path);
    CHECK(opens_word(c.opens) == expected["opens"].get<std::string>());
    CHECK(c.state == expected["state"].get<std::string>());
    CHECK(as_json(c.manifest) == expected["manifest"]);
    json parts = json::object();
    for (const auto& [p, part] : c.parts) parts[p] = {{"listed", part.listed}, {"hash", c.check(p)}};
    CHECK(parts == expected["parts"]);
    CHECK(sorted(c.unknown) == sorted(expected["unknown"]));
    CHECK(c.stopped == expected.value("stopped", false));
  }
  if (expected["opens"] != "kind") {
    CHECK_THROWS_AS(pbr::Results::open(path), pbr::Error);
    return;
  }
  const auto r = pbr::Results::open(path);
  CHECK(sorted(r.unknown()) == sorted(expected["unknown"]));
  CHECK(r.stopped() == expected.value("stopped", false));
  if (ordered.contains("tables"))
    for (const auto& [table_id, columns] : ordered["tables"].items()) {
      const auto got = r.columns(table_id);
      std::vector<std::string> got_ids, want_ids;
      for (const auto& c : got) got_ids.push_back(c.id);
      for (const auto& [id, values] : columns.items()) want_ids.push_back(id);
      INFO("table " << table_id);
      CHECK(got_ids == want_ids);  // the header's order
      for (const auto& c : got) same_cells(c.values, json(columns[c.id]), table_id + "/" + c.id);
    }
  json events = json::array(), parameters = json::array(), log = json::array();
  for (const auto& e : r.events())
    events.push_back({{"t", opt_bits(e.t)},
                      {"kind", opt(e.kind)},
                      {"name", opt(e.name)},
                      {"value", opt(e.value)},
                      {"note", opt(e.note)}});
  for (const auto& p : r.parameters())
    parameters.push_back({{"kind", opt(p.kind)},
                          {"name", opt(p.name)},
                          {"value", cell_json(p.value)},
                          {"type", opt(p.type)},
                          {"unit", opt(p.unit)},
                          {"path", opt(p.path)},
                          {"description", opt(p.description)}});
  for (const auto& l : r.log())
    log.push_back({{"wall", opt(l.wall)},
                   {"t", opt_bits(l.t)},
                   {"level", opt(l.level)},
                   {"source", opt(l.source)},
                   {"text", opt(l.text)}});
  CHECK(events == expected.value("events", json::array()));
  CHECK(parameters == expected.value("parameters", json::array()));
  CHECK(log == expected.value("log", json::array()));
  for (const auto* s : r.signals) {  // every signal reads as a series of its table's rows
    const auto series = r.series(s->string_or("id"));
    CHECK(series.value.size() == series.t.size());
  }
}

pbr::Datum value_of(const ojson& v, const std::string& type) {
  if (v.is_null()) return {};
  if (type == "f64") return from_bits(v.get<std::string>());
  if (type == "i64") return static_cast<std::int64_t>(std::stoll(v.get<std::string>()));
  if (type == "bool") return v.get<bool>();
  return v.get<std::string>();
}

std::optional<std::string> opt_text(const ojson& row, const char* key) {
  if (!row.contains(key) || row[key].is_null()) return std::nullopt;
  return row[key].get<std::string>();
}

std::optional<double> opt_double(const ojson& row, const char* key) {
  if (!row.contains(key) || row[key].is_null()) return std::nullopt;
  return from_bits(row[key].get<std::string>());
}

void write_case(const fs::path& c, const fs::path& out, pbr::Form form) {
  const auto given = read_json<ojson>(c / "input.json");
  if (fs::exists(c / "source")) {  // a rewrite
    pbr::ResultsEdit edit;
    if (given.contains("title")) edit.title = given["title"].get<std::string>();
    if (given.contains("add_view")) edit.add_view = from_json(given["add_view"]);
    pbr::rewrite_results(c / (form == pbr::Form::folder ? "source" : "source.pbr"), out, edit, form);
    return;
  }
  const pbr::Value manifest = from_json(given["manifest"]);
  if (given.contains("parts")) {  // a container writer
    pbr::Writer w(out, manifest);
    for (const auto& p : given["parts"]) {
      const std::string data =
          p.contains("base64") ? base64(p["base64"].get<std::string>()) : p["text"].get<std::string>();
      w.add(p["path"].get<std::string>(), data, p["type"].get<std::string>(), p.value("role", std::string()),
            p.contains("extra") ? from_json(p["extra"]) : pbr::Value());
    }
    w.close(form);
    return;
  }
  pbr::ResultsWriter w(out, manifest);
  if (given.contains("sources"))
    for (const auto& s : given["sources"])
      w.source(s["path"].get<std::string>(), s["text"].get<std::string>(), s.value("copied", std::string()));
  std::map<std::string, std::string> types;
  for (const auto& s : manifest.at("results").at("signal").items())
    for (const auto& e : pbr::element_ids(s)) types[e] = pbr::signal_type(s);
  if (given.contains("tables"))
    for (const auto& [table_id, columns] : given["tables"].items()) {
      std::vector<pbr::Column> cols;
      for (const auto& [id, values] : columns.items()) {
        pbr::Column col{id, {}};
        for (const auto& v : values) col.values.push_back(value_of(v, id == "t" ? "f64" : types.at(id)));
        cols.push_back(std::move(col));
      }
      w.table(table_id, cols);
    }
  if (given.contains("events")) {
    std::vector<pbr::Event> rows;
    for (const auto& e : given["events"])
      rows.push_back(
          {opt_double(e, "t"), opt_text(e, "kind"), opt_text(e, "name"), opt_text(e, "value"), opt_text(e, "note")});
    w.events(rows);
  }
  if (given.contains("parameters")) {
    std::vector<pbr::Parameter> rows;
    for (const auto& p : given["parameters"]) {
      const auto v = opt_text(p, "value");
      rows.push_back({opt_text(p, "kind"), opt_text(p, "name"), v ? pbr::Datum(*v) : pbr::Datum(), opt_text(p, "type"),
                      opt_text(p, "unit"), opt_text(p, "path"), opt_text(p, "description")});
    }
    w.parameters(rows);
  }
  if (given.contains("log")) {
    std::vector<pbr::LogLine> rows;
    for (const auto& l : given["log"])
      rows.push_back(
          {opt_text(l, "wall"), opt_double(l, "t"), opt_text(l, "level"), opt_text(l, "source"), opt_text(l, "text")});
    w.log(rows);
  }
  w.close(form);
}

void check_zip(const fs::path& path, const std::map<std::string, std::string>& want) {
  const auto c = pbr::Container::open(path);
  std::vector<std::string> got_parts, want_parts;
  for (const auto& [p, part] : c.parts) got_parts.push_back(p);
  for (const auto& [p, data] : want)
    if (p != "manifest.toml") want_parts.push_back(p);
  CHECK(got_parts == want_parts);
  CHECK(c.read("manifest.toml") == want.at("manifest.toml"));
  for (const auto& p : got_parts) {
    INFO(p);
    CHECK(c.read(p) == want.at(p));
    CHECK(c.check(p) == "ok");
  }
  const auto entries = pbr::list_zip(path);
  REQUIRE(!entries.empty());
  CHECK(entries.front().name == "manifest.toml");
  CHECK(entries.front().method == 0);
  for (const auto& e : entries) {
    INFO(e.name);
    CHECK(e.dos_date == 0x21);  // 1980-01-01
    CHECK(e.dos_time == 0);
    CHECK((e.flags & 0x800) != 0);
  }
#ifndef _WIN32
  if (std::system("command -v unzip >/dev/null 2>&1") == 0) {
    const std::string cmd = "unzip -tq '" + path.string() + "' >/dev/null";
    CHECK(std::system(cmd.c_str()) == 0);
  }
#endif
}

}  // namespace

TEST_CASE("pbr: numbers.csv, every double's one spelling and what a reader takes and refuses", "[pbr]") {
  pbr::Rows rows("numbers.csv", std::make_unique<StringStream>(slurp(fixtures() / "numbers.csv")));
  REQUIRE(rows.header() == std::vector<std::string>{"bits", "hex", "text", "use", "note"});
  pbr::Row row;
  int n = 0;
  while (rows.next(row)) {
    const std::string text = row[2].value_or(""), use = *row[3];
    INFO("text " << text << ", " << use << ": " << row[4].value_or(""));
    if (use == "refuse") {
      CHECK_THROWS_AS(pbr::parse_double(text), pbr::Error);
      continue;
    }
    const double want = from_bits(*row[0]);
    const double got = pbr::parse_double(text);
    if (std::isnan(want)) CHECK(std::isnan(got));
    else CHECK(bits(got) == *row[0]);
    if (use == "both") CHECK(pbr::format_double(want) == text);
    ++n;
  }
  CHECK(n > 40);
}

TEST_CASE("pbr: every read/ fixture reads to its expected values", "[pbr]") {
  int n = 0;
  for (const auto& [name, c] : cases("read")) {
    const auto expected = read_json<json>(c / "expected.json");
    const auto ordered = read_json<ojson>(c / "expected.json");
    for (const auto& form : expected["forms"]) {
      DYNAMIC_SECTION(name << " (" << form.get<std::string>() << ")") {
        check_read(c / (form == "folder" ? "folder" : "file.pbr"), expected, ordered);
      }
      ++n;
    }
  }
  CHECK(n > 40);
}

TEST_CASE("pbr: every write/ fixture writes each part's exact bytes", "[pbr]") {
  TempDir tmp;
  int n = 0;
  for (const auto& [name, c] : cases("write")) {
    const auto want = files_of(c / "folder");
    for (const auto form : {pbr::Form::folder, pbr::Form::zip}) {
      const std::string form_name = form == pbr::Form::folder ? "folder" : "zip";
      DYNAMIC_SECTION(name << " (" << form_name << ")") {
        const fs::path out = tmp.path / (name + "-" + form_name + ".pbr");
        write_case(c, out, form);
        if (form == pbr::Form::folder) {
          const auto got = files_of(out);
          std::vector<std::string> got_names, want_names;
          for (const auto& [p, d] : got) got_names.push_back(p);
          for (const auto& [p, d] : want) want_names.push_back(p);
          CHECK(got_names == want_names);
          for (const auto& [p, data] : want) {
            INFO(p);
            CHECK(got.contains(p));
            if (got.contains(p)) CHECK(got.at(p) == data);
          }
        } else {
          check_zip(out, want);
        }
        for (const auto& e : fs::directory_iterator(tmp.path))  // nothing left beside: no .writing, no .zipping
          CHECK(e.path().filename().string().front() != '.');
      }
    }
    ++n;
  }
  CHECK(n >= 11);
}

TEST_CASE("pbr: a writer appends rows as it goes, and a crash leaves a readable folder", "[pbr]") {
  TempDir tmp;
  const fs::path target = tmp.path / "run.pbr";
  pbr::Value m;
  m.set("created", pbr::Value::datetime("2026-12-09T14:42:09Z"));
  pbr::Value origin;
  origin.set("app", "simplicial");
  m.set("origin", origin);
  pbr::Value signal;
  signal.set("id", "x");
  signal.set("table", "main");
  pbr::Value results;
  results.set("signal", pbr::Value::array({signal}));
  m.set("results", results);
  {
    pbr::ResultsWriter w(target, m);
    auto& rows = w.open_table("main", {"t", "x"});
    rows.append({0.0, 1.0});
    rows.append({0.5, std::numeric_limits<double>::quiet_NaN()});
    rows.flush();
    // the folder beside the target is a results file while it writes
    const auto r = pbr::Results::open(tmp.path / ".run.pbr.writing");
    CHECK(r.stopped());
    const auto cols = r.columns("main");
    REQUIRE(cols.size() == 2);
    CHECK(cols[1].values.size() == 2);
    rows.append({1.0, -0.0});
    w.close();
  }
  const auto r = pbr::Results::open(target);
  CHECK(!r.stopped());
  CHECK(r.table("main")->at("rows").as_int() == 3);
  const auto s = r.series("x");
  REQUIRE(s.t.size() == 3);
  CHECK(bits(std::get<double>(s.value[2][0])) == "8000000000000000");
  for (const auto& [p, status] : r.check()) CHECK(status == "ok");
}

TEST_CASE("pbr: some of a results file, its signals and its time, the rest kept as it was", "[pbr]") {
  TempDir tmp;
  const fs::path whole = tmp.path / "whole.pbr";
  pbr::Value m;
  m.set("created", pbr::Value::datetime("2026-12-09T14:42:09Z"));
  m.set("title", "A run");
  pbr::Value results;
  pbr::Value ctrl;
  ctrl.set("id", "ctrl");
  ctrl.set("kind", "changes");
  results.set("table", pbr::Value::array({ctrl}));
  const auto signal = [](const std::string& id, const std::string& table, int width = 0) {
    pbr::Value s;
    s.set("id", id);
    s.set("table", table);
    if (width) s.set("shape", pbr::Value::array({pbr::Value(std::int64_t{width})}));
    return s;
  };
  results.set("signal", pbr::Value::array({signal("x", "main"), signal("v", "main", 2), signal("u", "ctrl")}));
  pbr::Value view;
  view.set("name", "both");
  view.set("signals", pbr::Value::array({pbr::Value("x"), pbr::Value("u")}));
  pbr::Value only_u;
  only_u.set("name", "u alone");
  only_u.set("signals", pbr::Value::array({pbr::Value("u")}));
  results.set("view", pbr::Value::array({view, only_u}));
  m.set("results", results);
  {
    pbr::ResultsWriter w(whole, m);
    auto& main = w.open_table("main", {"t", "x", "v[1]", "v[2]"});
    for (int i = 0; i <= 8; ++i) main.append({i * 0.25, i * 1.0, -0.0, std::numeric_limits<double>::quiet_NaN()});
    auto& changes = w.open_table("ctrl", {"t", "u"});
    changes.append({0.0, 1.0});
    changes.append({0.3, 2.0});
    changes.append({0.8, 3.0});
    changes.append({1.5, 4.0});
    w.events({{.t = 0.25, .kind = "monitor", .name = "a"},
              {.t = 0.75, .kind = "monitor", .name = "b"},
              {.kind = "note", .name = "untimed"},
              {.t = 2.0, .kind = "stop", .name = "run-1", .value = std::string("finished")}});
    w.parameters({{.kind = "variable", .name = "k", .value = 2.0},
                  {.kind = "prop", .name = "mass", .value = 1.5},
                  {.kind = "setting", .name = "dt", .value = 0.25}});
    w.add("extensions/other/kept.txt", "an app's own\n", "text/plain", "extension");
    w.close();
  }

  SECTION("some signals: a table none of them is on goes, a dropped signal's columns go, the views follow") {
    const fs::path some = tmp.path / "some.pbr";
    pbr::subset_results(whole, some, {.signals = std::vector<std::string>{"x"}});
    const auto r = pbr::Results::open(some);
    REQUIRE(r.tables.size() == 1);
    CHECK(r.tables[0]->string_or("id") == "main");
    CHECK(r.table("main")->at("rows").as_int() == 9);
    REQUIRE(r.signals.size() == 1);
    CHECK(r.signals[0]->string_or("id") == "x");
    const auto cols = r.columns("main");
    REQUIRE(cols.size() == 2);
    CHECK(cols[1].id == "x");
    CHECK(!r.container.parts.contains("tables/ctrl.csv"));
    const auto& views = r.manifest().at("results").at("view");
    REQUIRE(views.size() == 1);
    CHECK(views.items()[0].at("signals").size() == 1);
    CHECK(r.manifest().at("title").as_string() == "A run");
    CHECK(r.container.read("extensions/other/kept.txt") == "an app's own\n");
    CHECK(r.parameters().size() == 3);
    for (const auto& [p, status] : r.check()) CHECK(status == "ok");
  }

  SECTION("a time range, and parameters' kinds left out") {
    const fs::path part = tmp.path / "part.pbr";
    pbr::subset_results(whole, part, {.range = std::pair{0.5, 1.0}, .drop_parameters = {"variable", "prop"}});
    const auto r = pbr::Results::open(part);
    const auto x = r.series("x");
    REQUIRE(x.t.size() == 3);
    CHECK(x.t.front() == 0.5);
    CHECK(x.t.back() == 1.0);
    const auto v = r.series("v");
    CHECK(bits(std::get<double>(v.value[0][0])) == "8000000000000000");
    CHECK(std::isnan(std::get<double>(v.value[0][1])));
    // a changes table keeps the value at the range's start: its last row before it
    const auto u = r.series("u");
    REQUIRE(u.t.size() == 2);
    CHECK(u.t[0] == 0.3);
    CHECK(u.t[1] == 0.8);
    CHECK(r.table("ctrl")->at("rows").as_int() == 2);
    const auto events = r.events();
    // the run's stop is kept outside the range: it says how the run ended
    REQUIRE(events.size() == 3);
    CHECK(events[0].name == "b");
    CHECK(events[1].name == "untimed");
    CHECK(events[2].kind == "stop");
    const auto params = r.parameters();
    REQUIRE(params.size() == 1);
    CHECK(params[0].kind == "setting");
    const auto& run = r.manifest().at("results").at("run");
    CHECK(run.at("start").as_double() == 0.5);
    CHECK(run.at("stop").as_double() == 1.0);
    CHECK(r.manifest().at("results").at("view").size() == 2);
    for (const auto& [p, status] : r.check()) CHECK(status == "ok");
  }
}
