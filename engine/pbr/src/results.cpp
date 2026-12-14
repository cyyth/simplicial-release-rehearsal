// The results kind (results.md): reading its tables, events, parameters and log, and writing them.
#include <paperboat/pbr/results.hpp>

#include <algorithm>
#include <chrono>
#include <cstdio>

#include "internal.hpp"

namespace paperboat::pbr {

namespace {

const std::set<std::string> kTableKinds = {"variable", "fixed", "changes"};
const std::set<std::string> kTypes = {"f64", "i64", "bool", "text"};
const std::set<std::string> kPrimaryRoles = {"flow", "model", "script", "cell"};
const std::vector<std::string> kEventsHeader = {"t", "kind", "name", "value", "note"};
const std::vector<std::string> kParametersHeader = {"kind", "name", "value", "type", "unit", "path", "description"};
const std::vector<std::string> kLogHeader = {"wall", "t", "level", "source", "text"};

const std::map<KeyPath, std::vector<std::string>>& results_keys() {
  static const std::map<KeyPath, std::vector<std::string>> keys = {
      {{"results"}, {"model", "guaranteed", "reference", "tolerance", "run", "solver", "table", "signal", "view"}},
      {{"results", "tolerance"}, {"rtol", "atol"}},
      {{"results", "run"}, {"id", "status", "started", "finished", "start", "stop"}},
      {{"results", "solver"}, {"name", "rtol", "atol", "dt", "max_step"}},
      {{"results", "table"}, {"id", "part", "kind", "unit", "dt", "rows"}},
      {{"results", "signal"},
       {"id", "table", "name", "unit", "display_unit", "path", "description", "type", "interpolation", "shape",
        "tolerance"}},
      {{"results", "signal", "tolerance"}, {"rtol", "atol"}},
      {{"results", "view"}, {"name", "mode", "signals", "x", "y", "cursors", "display_units", "hidden"}},
  };
  return keys;
}

std::vector<const Value*> items(const Value& manifest, std::string_view key) {
  std::vector<const Value*> out;
  const Value* section = manifest.find("results");
  const Value* v = section && section->is_table() ? section->find(key) : nullptr;
  if (v && v->is_array())
    for (const auto& x : v->items())
      if (x.is_table()) out.push_back(&x);
  return out;
}

bool contains(const std::vector<std::string>& v, const std::string& k) {
  return std::find(v.begin(), v.end(), k) != v.end();
}

// What a reader of results 1.0 doesn't know (results.md, "Newer files"): keys, table kinds, signal types and columns
// no signal names.
std::vector<std::string> results_unknown(const Container& c) {
  std::vector<std::string> found;
  const Value* section = c.manifest.find("results");
  if (!section || !section->is_table()) return found;
  const auto& keys = results_keys();
  for (const auto& k : section->keys())
    if (!contains(keys.at({"results"}), k)) found.push_back("key results." + k);
  if (const Value* run = section->find("run"); run && run->is_table())
    for (const auto& k : run->keys())
      if (!contains(keys.at({"results", "run"}), k)) found.push_back("key results.run." + k);
  for (const char* n : {"table", "signal", "view"}) {
    const std::string name = n;
    const auto list = items(c.manifest, name);
    for (std::size_t i = 0; i < list.size(); ++i)
      for (const auto& k : list[i]->keys())
        if (!contains(keys.at({"results", name}), k))
          found.push_back("key results." + name + "[" + std::to_string(i) + "]." + k);
  }
  const auto tables = items(c.manifest, "table");
  const auto signals = items(c.manifest, "signal");
  for (const auto* t : tables)
    if (!kTableKinds.contains(t->string_or("kind"))) found.push_back("table " + t->string_or("id"));
  for (const auto* s : signals)
    if (!kTypes.contains(signal_type(*s))) found.push_back("signal " + s->string_or("id"));
  for (const auto* t : tables) {
    const std::string part = t->string_or("part");
    if (!c.parts.contains(part)) continue;
    std::set<std::string> named = {"t"};
    for (const auto* s : signals)
      if (s->string_or("table") == t->string_or("id"))
        for (auto& e : element_ids(*s)) named.insert(std::move(e));
    try {
      const Rows rows = c.csv(part);
      for (const auto& h : rows.header())
        if (!named.contains(h)) found.push_back("column " + t->string_or("id") + "/" + h);
    } catch (const Error&) {
      // said when the table is read
    }
  }
  return found;
}

}  // namespace

const Kind& results_kind() {
  static const Kind kind = [] {
    Kind k;
    k.name = "results";
    k.major = 1;
    k.minor = 0;
    k.roles = {"table", "events", "parameters"};
    k.keys = results_keys();
    k.inline_keys = {"tolerance"};
    k.unknown = results_unknown;
    return k;
  }();
  return kind;
}

std::string signal_type(const Value& signal) {
  const Value* t = signal.find("type");
  return t && t->is_string() ? t->as_string() : "f64";
}

std::vector<std::string> element_ids(const Value& signal) {
  const std::string id = signal.string_or("id");
  const Value* shape = signal.find("shape");
  if (!shape || !shape->is_array() || shape->size() == 0) return {id};
  std::vector<std::int64_t> dims;
  for (const auto& d : shape->items()) dims.push_back(d.as_int());
  std::vector<std::string> out;
  std::vector<std::int64_t> idx(dims.size(), 1);
  for (const auto d : dims)
    if (d <= 0) return out;
  for (;;) {
    std::string e = id + "[";
    for (std::size_t i = 0; i < idx.size(); ++i) e += (i ? "," : "") + std::to_string(idx[i]);
    out.push_back(e + "]");
    std::size_t i = idx.size();
    while (i > 0 && idx[i - 1] == dims[i - 1]) idx[--i] = 1;
    if (i == 0) break;
    ++idx[i - 1];
  }
  return out;
}

Datum decode(const Cell& cell, std::string_view type) {
  if (!cell) return {};
  if (type == "f64") return parse_double(*cell);
  if (type == "i64") return parse_i64(*cell);
  if (type == "bool") return parse_bool(*cell);
  return *cell;
}

// ---- reading ----

Results::Results(Container c) : container(std::move(c)) {
  tables = items(container.manifest, "table");
  for (const auto* s : items(container.manifest, "signal"))
    if (kTypes.contains(signal_type(*s))) signals.push_back(s);
}

Results Results::open(const std::filesystem::path& source) {
  Container c = Container::open(source);
  if (c.opens != Opens::kind || c.kind != "results")
    throw Error(source.string() + ": a " + c.kind + " " + c.kind_version + " file, not results " +
                std::string(kResultsVersion) + ": it opens as a container only");
  return Results(std::move(c));
}

const Value* Results::table(std::string_view id) const {
  for (const auto* t : tables)
    if (t->string_or("id") == id) return t;
  return nullptr;
}

const Value* Results::signal(std::string_view id) const {
  for (const auto* s : signals)
    if (s->string_or("id") == id) return s;
  return nullptr;
}

const Value* Results::primary_source() const {
  if (const Value* sources = manifest().find("source"); sources && sources->is_array())
    for (const auto& s : sources->items())
      if (s.is_table() && kPrimaryRoles.contains(s.string_or("role"))) return &s;
  return nullptr;
}

std::vector<std::pair<std::string, std::string>> Results::types(std::string_view table_id) const {
  std::vector<std::pair<std::string, std::string>> out = {{"t", "f64"}};
  for (const auto* s : signals)
    if (s->string_or("table") == table_id)
      for (auto& e : element_ids(*s)) out.emplace_back(std::move(e), signal_type(*s));
  return out;
}

Results::TableRows::TableRows(Rows rows, std::vector<std::pair<std::size_t, std::string>> keep,
                              std::vector<std::string> ids)
    : rows_(std::move(rows)), keep_(std::move(keep)), ids_(std::move(ids)) {}

bool Results::TableRows::next(std::vector<Datum>& row) {
  if (!rows_.next(cells_)) return false;
  row.clear();
  try {
    for (const auto& [i, type] : keep_) row.push_back(decode(cells_[i], type));
  } catch (const Error& e) {
    throw Error(rows_.path() + ", row " + std::to_string(rows_.row_number()) + ": " + e.what());
  }
  return true;
}

Results::TableRows Results::rows(std::string_view table_id) const {
  const Value* t = table(table_id);
  if (!t) throw Error("no table " + std::string(table_id));
  const auto known = types(table_id);
  Rows rows = container.csv(t->string_or("part"));
  std::vector<std::pair<std::size_t, std::string>> keep;
  std::vector<std::string> ids;
  for (std::size_t i = 0; i < rows.header().size(); ++i)
    for (const auto& [id, type] : known)
      if (id == rows.header()[i]) {
        keep.emplace_back(i, type);
        ids.push_back(id);
        break;
      }
  return TableRows(std::move(rows), std::move(keep), std::move(ids));
}

std::vector<Column> Results::columns(std::string_view table_id) const {
  auto r = rows(table_id);
  std::vector<Column> out;
  for (const auto& id : r.ids()) out.push_back({id, {}});
  std::vector<Datum> row;
  while (r.next(row))
    for (std::size_t i = 0; i < row.size(); ++i) out[i].values.push_back(std::move(row[i]));
  return out;
}

Series Results::series(std::string_view signal_id) const {
  const Value* s = signal(signal_id);
  if (!s) throw Error("no signal " + std::string(signal_id));
  const auto cols = columns(s->string_or("table"));
  Series out;
  out.signal = s;
  const auto ids = element_ids(*s);
  std::vector<const Column*> parts;
  const Column* t = nullptr;
  for (const auto& c : cols) {
    if (c.id == "t") t = &c;
  }
  for (const auto& id : ids)
    for (const auto& c : cols)
      if (c.id == id) parts.push_back(&c);
  if (!t || parts.size() != ids.size())
    throw Error("signal " + std::string(signal_id) + ": its columns are not in its table");
  for (std::size_t r = 0; r < t->values.size(); ++r) {
    const auto* tv = std::get_if<double>(&t->values[r]);
    out.t.push_back(tv ? *tv : 0.0);
    std::vector<Datum> v;
    for (const auto* p : parts) v.push_back(p->values[r]);
    out.value.push_back(std::move(v));
  }
  return out;
}

namespace {
template <typename F>
void each_row(const Container& c, const std::string& path, F&& f) {
  if (!c.parts.contains(path)) return;
  Rows rows = c.csv(path);
  const auto& header = rows.header();
  Row row;
  while (rows.next(row)) {
    auto cell = [&](std::string_view name) -> Cell {
      for (std::size_t i = 0; i < header.size(); ++i)
        if (header[i] == name) return row[i];
      return std::nullopt;
    };
    try {
      f(cell);
    } catch (const Error& e) {
      throw Error(path + ", row " + std::to_string(rows.row_number()) + ": " + e.what());
    }
  }
}

std::optional<double> double_cell(const Cell& c) {
  if (!c) return std::nullopt;
  return parse_double(*c);
}
}  // namespace

std::vector<Event> Results::events() const {
  std::vector<Event> out;
  each_row(container, "events.csv", [&](auto cell) {
    out.push_back({double_cell(cell("t")), cell("kind"), cell("name"), cell("value"), cell("note")});
  });
  return out;
}

std::vector<Parameter> Results::parameters() const {
  std::vector<Parameter> out;
  each_row(container, "parameters.csv", [&](auto cell) {
    const Cell v = cell("value");
    out.push_back({cell("kind"), cell("name"), v ? Datum(*v) : Datum(), cell("type"), cell("unit"), cell("path"),
                   cell("description")});
  });
  return out;
}

std::vector<LogLine> Results::log() const {
  std::vector<LogLine> out;
  each_row(container, "log.csv", [&](auto cell) {
    out.push_back({cell("wall"), double_cell(cell("t")), cell("level"), cell("source"), cell("text")});
  });
  return out;
}

std::map<std::string, std::string> Results::check() const {
  std::map<std::string, std::string> out;
  for (const auto& [path, part] : container.parts) out[path] = container.check(path);
  return out;
}

// ---- writing ----

namespace {

// The keys results.md gives as doubles: a whole number given for one is written as a double (container.md 2.7).
void doubles(Value& v) {
  if (v.is_integer()) {
    v = Value(static_cast<double>(v.as_int()));
  } else if (v.is_array() || v.is_table()) {
    for (auto& x : v.items()) doubles(x);
  }
}

void make_doubles(Value& m) {
  Value* section = m.find("results");
  if (!section || !section->is_table()) return;
  static const std::vector<std::pair<std::string, std::string>> keys = {
      {"run", "start"},    {"run", "stop"},  {"table", "dt"},         {"view", "x"},
      {"view", "cursors"}, {"view", "y"},    {"signal", "tolerance"}, {"solver", "rtol"},
      {"solver", "atol"},  {"solver", "dt"}, {"solver", "max_step"}};
  if (Value* tol = section->find("tolerance"); tol && tol->is_table()) doubles(*tol);
  for (const auto& [sub, key] : keys) {
    Value* v = section->find(sub);
    if (!v) continue;
    std::vector<Value*> list;
    if (v->is_array())
      for (auto& x : v->items()) list.push_back(&x);
    else if (v->is_table()) list.push_back(v);
    for (auto* item : list)
      if (item->is_table())
        if (Value* x = item->find(key)) doubles(*x);
  }
}

std::string cell_text(const Datum& d, const std::string& type) {
  if (type == "f64") {
    if (const auto* x = std::get_if<double>(&d)) return format_double(*x);
    if (const auto* i = std::get_if<std::int64_t>(&d)) return format_double(static_cast<double>(*i));
  } else if (type == "i64") {
    if (const auto* i = std::get_if<std::int64_t>(&d)) return std::to_string(*i);
    if (const auto* s = std::get_if<std::string>(&d)) return std::to_string(parse_i64(*s));
  } else if (type == "bool") {
    if (const auto* b = std::get_if<bool>(&d)) return *b ? "1" : "0";
  } else {
    if (const auto* s = std::get_if<std::string>(&d)) return *s;
  }
  throw Error("a value that is not " + type);
}

Cell to_cell(const Datum& d, const std::string& type) {
  if (std::holds_alternative<std::monostate>(d)) return std::nullopt;
  return cell_text(d, type);
}

std::string source_copy(const std::string& path) {
  std::string out = "sources/";
  std::size_t start = 0;
  for (;;) {
    const auto slash = path.find('/', start);
    std::string name = path.substr(start, slash == std::string::npos ? std::string::npos : slash - start);
    if (slash != std::string::npos) {
      if (name.size() > 4 && name.ends_with(".pst")) name.resize(name.size() - 4);
      out += name + "/";
      start = slash + 1;
    } else {
      return out + name;
    }
  }
}

std::string compiler() {
#if defined(__clang__)
  return "c++ clang " + std::to_string(__clang_major__) + "." + std::to_string(__clang_minor__) + "." +
         std::to_string(__clang_patchlevel__);
#elif defined(__GNUC__)
  return "c++ gcc " + std::to_string(__GNUC__) + "." + std::to_string(__GNUC_MINOR__) + "." +
         std::to_string(__GNUC_PATCHLEVEL__);
#elif defined(_MSC_VER)
  return "c++ msvc " + std::to_string(_MSC_VER);
#else
  return "c++";
#endif
}

std::string now_utc() {
  const auto t = std::chrono::floor<std::chrono::seconds>(std::chrono::system_clock::now());
  const auto d = std::chrono::floor<std::chrono::days>(t);
  const std::chrono::year_month_day ymd{d};
  const std::chrono::hh_mm_ss hms{t - d};
  char b[32];
  std::snprintf(b, sizeof b, "%04d-%02u-%02uT%02d:%02d:%02dZ", static_cast<int>(ymd.year()),
                static_cast<unsigned>(ymd.month()), static_cast<unsigned>(ymd.day()),
                static_cast<int>(hms.hours().count()), static_cast<int>(hms.minutes().count()),
                static_cast<int>(hms.seconds().count()));
  return b;
}

}  // namespace

void ResultsWriter::TableRows::append(const std::vector<Datum>& row) {
  if (row.size() != ids_.size())
    throw Error("table " + id_ + ": " + std::to_string(row.size()) + " values for " + std::to_string(ids_.size()) +
                " columns");
  Row cells;
  for (std::size_t i = 0; i < row.size(); ++i) {
    try {
      cells.push_back(to_cell(row[i], types_[i]));
    } catch (const Error& e) {
      throw Error("table " + id_ + ", column " + ids_[i] + ": " + e.what());
    }
  }
  *out_ << format_row(cells);
  ++rows_;
}

ResultsWriter::ResultsWriter(const std::filesystem::path& target, Value manifest, std::size_t copy_limit)
    : manifest_(std::move(manifest)), copy_limit_(copy_limit) {
  manifest_.set("kind", "results");
  if (!manifest_.contains("kind_version")) manifest_.set("kind_version", std::string(kResultsVersion));
  if (!manifest_.contains("created")) manifest_.set("created", Value::datetime(now_utc()));
  if (!manifest_.contains("origin")) {
    Value origin;
    origin.set("app", "script");
    origin.set("engine_version", compiler());
    manifest_.set("origin", origin);
  }
  Value& section = manifest_.get_or_add("results", Value::table());
  section.get_or_add("table", Value::array());
  section.get_or_add("signal", Value::array());
  make_doubles(manifest_);
  w_ = std::make_unique<Writer>(target, manifest_, &results_kind());
}

Value& ResultsWriter::table_entry(const std::string& id) {
  Value& list = manifest_.find("results")->get_or_add("table", Value::array());
  for (auto& t : list.items())
    if (t.string_or("id") == id) return t;
  Value t;
  t.set("id", id);
  t.set("kind", "variable");
  list.push_back(std::move(t));
  return list.items().back();
}

std::vector<std::string> ResultsWriter::column_types(const std::string& table_id, const std::vector<std::string>& ids,
                                                     const std::vector<Column>* columns) {
  Value& signals = *manifest_.find("results")->find("signal");
  std::map<std::string, std::string> by_column;
  for (const auto& s : signals.items())
    if (s.string_or("table") == table_id)
      for (const auto& e : element_ids(s)) by_column[e] = signal_type(s);
  if (ids.empty() || ids[0] != "t") throw Error("table " + table_id + ": its first column is t");
  std::vector<std::string> types = {"f64"};
  for (std::size_t i = 1; i < ids.size(); ++i) {
    const auto& id = ids[i];
    if (!by_column.contains(id)) {
      if (id.find('[') != std::string::npos)
        throw Error("table " + table_id + ": column " + id + " has no signal (an element of one with a shape?)");
      std::string type = "f64";
      if (columns) {
        bool any = false, all_bool = true, all_text = true;
        for (const auto& c : *columns)
          if (c.id == id)
            for (const auto& v : c.values) {
              if (std::holds_alternative<std::monostate>(v)) continue;
              any = true;
              all_bool = all_bool && std::holds_alternative<bool>(v);
              all_text = all_text && std::holds_alternative<std::string>(v);
            }
        if (any && all_bool) type = "bool";
        else if (any && all_text) type = "text";
      }
      Value s;
      s.set("id", id);
      s.set("table", table_id);
      if (type != "f64") s.set("type", type);
      signals.push_back(std::move(s));
      by_column[id] = type;
    }
    types.push_back(by_column[id]);
  }
  return types;
}

ResultsWriter::TableRows& ResultsWriter::open_table(const std::string& table_id, const std::vector<std::string>& ids) {
  const auto types = column_types(table_id, ids, nullptr);
  Value& entry = table_entry(table_id);
  std::string path = entry.string_or("part");
  if (path.empty()) path = "tables/" + table_id + ".csv";
  entry.set("part", path);
  auto rows = std::make_unique<TableRows>();
  rows->id_ = table_id;
  rows->ids_ = ids;
  rows->types_ = types;
  rows->out_ = &w_->append(path, "text/csv", "table");
  Row header(ids.begin(), ids.end());
  *rows->out_ << format_row(header);
  auto& out = *(tables_[table_id] = std::move(rows));
  w_->manifest = manifest_;
  w_->write_manifest();
  return out;
}

void ResultsWriter::table(const std::string& table_id, const std::vector<Column>& columns) {
  std::vector<std::string> ids;
  for (const auto& c : columns) {
    ids.push_back(c.id);
    if (c.values.size() != columns.front().values.size())
      throw Error("table " + table_id + ": columns of different lengths");
  }
  const auto types = column_types(table_id, ids, &columns);
  Value& entry = table_entry(table_id);
  if (!entry.contains("part")) entry.set("part", "tables/" + table_id + ".csv");
  auto rows = std::make_unique<TableRows>();
  rows->id_ = table_id;
  rows->ids_ = ids;
  rows->types_ = types;
  rows->out_ = &w_->append(entry.string_or("part"), "text/csv", "table");
  *rows->out_ << format_row(Row(ids.begin(), ids.end()));
  const std::size_t n = columns.empty() ? 0 : columns.front().values.size();
  std::vector<Datum> row(columns.size());
  for (std::size_t r = 0; r < n; ++r) {
    for (std::size_t i = 0; i < columns.size(); ++i) row[i] = columns[i].values[r];
    rows->append(row);
  }
  tables_[table_id] = std::move(rows);
}

void ResultsWriter::source(const std::string& path, std::string_view data, const std::string& copied,
                           const std::string& role) {
  Value& sources = manifest_.get_or_add("source", Value::array());
  Value* entry = nullptr;
  for (auto& s : sources.items())
    if (s.string_or("path") == path) entry = &s;
  if (!entry) {
    Value s;
    s.set("path", path);
    if (!role.empty()) s.set("role", role);
    sources.push_back(std::move(s));
    entry = &sources.items().back();
  }
  entry->set("sha256", "sha256:" + sha256_hex(data));
  entry->set("bytes", static_cast<std::int64_t>(data.size()));
  if (is_utf8(data) && copied_ + data.size() <= copy_limit_) {
    const std::string to = copied.empty() ? source_copy(path) : copied;
    entry->set("copied", to);
    copied_ += data.size();
    w_->add(to, data, media_type(path), "source");
  } else {
    entry->erase("copied");
  }
}

void ResultsWriter::add(const std::string& path, std::string_view data, const std::string& type,
                        const std::string& role) {
  w_->add(path, data, type, role);
}

void ResultsWriter::events(const std::vector<Event>& rows) {
  auto& f = w_->append("events.csv", "text/csv", "events");
  f << format_row(Row(kEventsHeader.begin(), kEventsHeader.end()));
  for (const auto& e : rows)
    f << format_row({e.t ? Cell(format_double(*e.t)) : Cell(), e.kind, e.name, e.value, e.note});
}

void ResultsWriter::parameters(const std::vector<Parameter>& rows) {
  auto& f = w_->append("parameters.csv", "text/csv", "parameters");
  f << format_row(Row(kParametersHeader.begin(), kParametersHeader.end()));
  for (const auto& p : rows) {
    std::string type = p.type.value_or("");
    Cell value;
    if (const auto* s = std::get_if<std::string>(&p.value)) {
      value = *s;
      if (type.empty()) type = "text";
    } else if (!std::holds_alternative<std::monostate>(p.value)) {
      if (type.empty())
        type = std::holds_alternative<bool>(p.value)           ? "bool"
               : std::holds_alternative<std::int64_t>(p.value) ? "i64"
                                                               : "f64";
      value = cell_text(p.value, type);
    } else if (type.empty()) {
      type = "text";
    }
    f << format_row({p.kind, p.name, value, type, p.unit, p.path, p.description});
  }
}

void ResultsWriter::log(const std::vector<LogLine>& rows) {
  auto& f = w_->append("log.csv", "text/csv", "log");
  f << format_row(Row(kLogHeader.begin(), kLogHeader.end()));
  for (const auto& l : rows)
    f << format_row({l.wall, l.t ? Cell(format_double(*l.t)) : Cell(), l.level, l.source, l.text});
}

void ResultsWriter::close(Form form) {
  for (const auto& [id, rows] : tables_) table_entry(id).set("rows", rows->rows());
  w_->manifest = manifest_;
  w_->close(form);
}

void ResultsWriter::abort() { w_->abort(); }

void rewrite_results(const std::filesystem::path& source, const std::filesystem::path& target, const ResultsEdit& edit,
                     Form form) {
  rewrite(
      source, target,
      [&](Value& m) {
        if (edit.title) m.set("title", *edit.title);
        if (edit.description) m.set("description", *edit.description);
        Value& section = m.get_or_add("results", Value::table());
        if (edit.views) section.set("view", Value::array(*edit.views));
        if (edit.add_view) section.get_or_add("view", Value::array()).push_back(*edit.add_view);
        make_doubles(m);
      },
      {}, form);
}

namespace {

// A part's [[part]] entry less what the writer fills in again (its bytes and hash), for a part written anew.
Value entry_extra(const Value& entry) {
  Value extra;
  for (std::size_t i = 0; i < entry.size(); ++i) {
    const auto& k = entry.keys()[i];
    if (k != "path" && k != "type" && k != "role" && k != "bytes" && k != "sha256") extra.set(k, entry.items()[i]);
  }
  return extra;
}

std::optional<double> time_of(const Row& row, std::size_t at) {
  if (at >= row.size() || !row[at]) return std::nullopt;
  try {
    return parse_double(*row[at]);
  } catch (const Error&) {
    return std::nullopt;
  }
}

std::size_t column_of(const std::vector<std::string>& header, std::string_view name) {
  return static_cast<std::size_t>(std::find(header.begin(), header.end(), name) - header.begin());
}

}  // namespace

void subset_results(const std::filesystem::path& source, const std::filesystem::path& target,
                    const ResultsSubset& subset, Form form) {
  const Results r = Results::open(source);
  const Container& c = r.container;
  const auto& range = subset.range;

  std::set<std::string> dropped;  // the signals left out, by id
  if (subset.signals) {
    const std::set<std::string> keep(subset.signals->begin(), subset.signals->end());
    for (const Value* s : items(c.manifest, "signal"))
      if (const std::string id = s->string_or("id"); !keep.contains(id)) dropped.insert(id);
  }
  // each table: its part, whether it stays, and the columns it drops
  struct Table {
    std::string id = {}, part = {}, kind = {};
    bool kept = true;
    std::set<std::string> drop = {};
  };
  std::vector<Table> tables;
  for (const Value* t : items(c.manifest, "table")) {
    Table table{t->string_or("id"), t->string_or("part"), t->string_or("kind")};
    bool any = false, kept = false;
    for (const Value* s : items(c.manifest, "signal")) {
      if (s->string_or("table") != table.id) continue;
      any = true;
      if (dropped.contains(s->string_or("id"))) {
        for (const auto& col : element_ids(*s)) table.drop.insert(col);
      } else {
        kept = true;
      }
    }
    table.kept = !any || kept;
    tables.push_back(std::move(table));
  }

  Value manifest = c.manifest;
  std::map<std::string, Value> listed;
  if (const Value* ps = manifest.find("part"); ps && ps->is_array())
    for (const auto& p : ps->items())
      if (p.is_table() && p.find("path") && p.at("path").is_string()) listed[p.at("path").as_string()] = p;
  manifest.erase("part");
  manifest.erase("format");
  manifest.erase("state");
  if (Value* section = manifest.find("results"); section && section->is_table()) {
    const auto filtered = [&](std::string_view key, const auto& keep) {
      Value* list = section->find(key);
      if (!list || !list->is_array()) return;
      Value out = Value::array();
      for (const auto& e : list->items())
        if (!e.is_table() || keep(e)) out.push_back(e);
      section->set(key, std::move(out));
    };
    filtered("table", [&](const Value& e) {
      const std::string id = e.string_or("id");
      return std::ranges::any_of(tables, [&](const Table& t) { return t.id == id && t.kept; });
    });
    filtered("signal", [&](const Value& e) { return !dropped.contains(e.string_or("id")); });
    if (Value* views = section->find("view"); views && views->is_array() && !dropped.empty()) {
      Value out = Value::array();
      for (const auto& v : views->items()) {
        if (!v.is_table()) {
          out.push_back(v);
          continue;
        }
        Value view = v;
        const auto without = [&](std::string_view key) {
          Value* list = view.find(key);
          if (!list || !list->is_array()) return;
          Value kept = Value::array();
          for (const auto& x : list->items())
            if (!x.is_string() || !dropped.contains(x.as_string())) kept.push_back(x);
          view.set(key, std::move(kept));
        };
        const Value* had = v.find("signals");
        without("signals");
        if (had && had->is_array() && had->size() > 0 && view.at("signals").size() == 0) continue;
        without("hidden");
        if (Value* units = view.find("display_units"); units && units->is_table()) {
          Value kept;
          for (std::size_t i = 0; i < units->size(); ++i)
            if (!dropped.contains(units->keys()[i])) kept.set(units->keys()[i], units->items()[i]);
          view.set("display_units", kept.size() ? kept : Value::table());
        }
        out.push_back(std::move(view));
      }
      if (out.size() > 0) section->set("view", std::move(out));
      else section->erase("view");
    }
    if (range) {
      Value& run = section->get_or_add("run", Value::table());
      run.set("start", range->first);
      run.set("stop", range->second);
    }
  }
  make_doubles(manifest);

  // what is written anew: the kept tables that lose a column or rows, events.csv in a range, parameters.csv's rows
  std::set<std::string> anew, gone;
  for (const auto& t : tables) {
    if (!t.kept) gone.insert(t.part);
    else if (!t.drop.empty() || range) anew.insert(t.part);
  }
  if (range && c.parts.contains("events.csv")) anew.insert("events.csv");
  if (!subset.drop_parameters.empty() && c.parts.contains("parameters.csv")) anew.insert("parameters.csv");

  Writer w(target, manifest, c.kind_spec);
  try {
    for (const auto& [path, part] : c.parts) {
      if (gone.contains(path) || anew.contains(path)) continue;
      const auto it = listed.find(path);
      w.keep(path, c.read(path), it == listed.end() ? std::nullopt : std::optional<Value>(it->second));
    }
    const auto open = [&](const std::string& path) -> std::ofstream& {
      const auto it = listed.find(path);
      const Value entry = it == listed.end() ? Value() : it->second;
      const std::string type = entry.string_or("type");
      return w.append(path, type.empty() ? media_type(path) : type, entry.string_or("role"), entry_extra(entry));
    };
    std::map<std::string, std::int64_t> counted;  // a table's rows, by its id
    for (const auto& t : tables) {
      if (!anew.contains(t.part) || !c.parts.contains(t.part)) continue;
      std::ofstream& out = open(t.part);
      Rows rows = c.csv(t.part);
      const auto& header = rows.header();
      std::vector<std::size_t> at;
      for (std::size_t i = 0; i < header.size(); ++i)
        if (!t.drop.contains(header[i])) at.push_back(i);
      const auto pick = [&](const Row& row) {
        Row cells;
        for (const auto i : at) cells.push_back(i < row.size() ? row[i] : Cell());
        return cells;
      };
      out << format_row(pick(Row(header.begin(), header.end())));
      const std::size_t ti = column_of(header, "t");
      std::int64_t n = 0;
      std::optional<Row> before;  // a changes table's last row before the range: its value at the start
      Row row;
      while (rows.next(row)) {
        if (range) {
          const auto x = time_of(row, ti);
          if (!x || *x < range->first) {
            if (t.kind == "changes") before = pick(row);
            continue;
          }
          if (*x > range->second) break;
          if (before) {
            out << format_row(*before);
            ++n;
            before.reset();
          }
        }
        out << format_row(pick(row));
        ++n;
      }
      if (before) {
        out << format_row(*before);
        ++n;
      }
      counted[t.id] = n;
    }
    if (anew.contains("events.csv")) {
      std::ofstream& out = open("events.csv");
      Rows rows = c.csv("events.csv");
      const auto& header = rows.header();
      out << format_row(Row(header.begin(), header.end()));
      const std::size_t ti = column_of(header, "t"), ki = column_of(header, "kind");
      Row row;
      while (rows.next(row)) {
        // the run's stop stays wherever it falls: it says how the run ended
        const bool stop = ki < row.size() && row[ki] && *row[ki] == "stop";
        const bool timed = ti < row.size() && row[ti];
        const auto x = time_of(row, ti);
        if (stop || !timed || (x && *x >= range->first && *x <= range->second)) out << format_row(row);
      }
    }
    if (anew.contains("parameters.csv")) {
      std::ofstream& out = open("parameters.csv");
      Rows rows = c.csv("parameters.csv");
      const auto& header = rows.header();
      out << format_row(Row(header.begin(), header.end()));
      const std::size_t ki = column_of(header, "kind");
      Row row;
      while (rows.next(row))
        if (ki >= row.size() || !row[ki] || !subset.drop_parameters.contains(*row[ki])) out << format_row(row);
    }
    if (Value* section = w.manifest.find("results"); section && section->is_table())
      if (Value* list = section->find("table"); list && list->is_array())
        for (auto& e : list->items())
          if (e.is_table() && e.find("rows"))
            if (const auto it = counted.find(e.string_or("id")); it != counted.end()) e.set("rows", it->second);
  } catch (...) {
    w.abort();
    throw;
  }
  w.close(form);
}

}  // namespace paperboat::pbr
