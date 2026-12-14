#pragma once
// The results kind of the Paperboat container (paperboat's docs/pbr/results.md): a run's signals, events, parameters
// and log.
//
//   auto r = paperboat::pbr::Results::open("runs/motor-step.pbr");
//   auto s = r.series("motor.w");                         // s.t, s.value (a vector's elements row-major), its entry
//   auto cols = r.columns("main");                        // {t, motor.w, ...}, each a column of cells
//
//   paperboat::pbr::ResultsWriter w("run.pbr", manifest); // a run as it goes: rows appended and flushed
//   auto& rows = w.open_table("main", {"t", "x"});
//   rows.append({0.0, 1.0});
//   w.close();
//
// Every double is written in the container's one spelling and read back bit for bit; what a newer minor adds is kept
// on rewrite and counted in `unknown`.
#include <paperboat/pbr/pbr.hpp>

#include <variant>

namespace paperboat::pbr {

inline constexpr std::string_view kResultsVersion = "1.0";  // the results kind's spec this library writes
inline constexpr std::size_t kCopyLimit = std::size_t{8} << 20;  // the plain-text sources copied in, in all (4.1)

// A table's cell as a value: missing, f64, i64, bool or text.
using Datum = std::variant<std::monostate, double, std::int64_t, bool, std::string>;

std::vector<std::string> element_ids(const Value& signal);  // its id, or pos[1], R[1,2]: 1-based, row-major
Datum decode(const Cell& cell, std::string_view type);       // a cell's text as its type's value
std::string signal_type(const Value& signal);                // its type, f64 when it says none

struct Column {
  std::string id;
  std::vector<Datum> values;
};

struct Series {
  const Value* signal = nullptr;  // its [[results.signal]] entry, in the Results it came from
  std::vector<double> t;
  std::vector<std::vector<Datum>> value;  // a row's value: one datum, or a vector's or matrix's elements row-major
};

// events.csv, parameters.csv and log.csv's rows. Read, every cell is its text but t; a missing cell is nullopt.
struct Event {
  std::optional<double> t = {};
  std::optional<std::string> kind = {}, name = {}, value = {}, note = {};
};
struct Parameter {
  std::optional<std::string> kind = {}, name = {};
  Datum value = {};  // read: its text, spelt as `type` says; written: a value, spelt as its type
  std::optional<std::string> type = {}, unit = {}, path = {}, description = {};
};
struct LogLine {
  std::optional<std::string> wall = {};  // RFC 3339 with Z
  std::optional<double> t = {};
  std::optional<std::string> level = {}, source = {}, text = {};
};

// A results file opened for reading: an Error unless it opens as results 1.x.
class Results {
 public:
  static Results open(const std::filesystem::path& source);

  Container container;
  const Value& manifest() const { return container.manifest; }
  std::vector<const Value*> tables;   // [[results.table]], in order
  std::vector<const Value*> signals;  // [[results.signal]] of a type this reader knows, in order
  const std::vector<std::string>& unknown() const { return container.unknown; }
  bool stopped() const { return container.stopped; }

  const Value* table(std::string_view id) const;
  const Value* signal(std::string_view id) const;
  const Value* primary_source() const;  // the first [[source]] whose role is flow, model, script or cell

  // A table's known columns, t and each signal's (a vector's elements by their ids), in the header's order.
  std::vector<Column> columns(std::string_view table_id) const;
  // A table's rows as they are read: `row` gets each known column's value, in columns()' order; false at the end.
  class TableRows {
   public:
    const std::vector<std::string>& ids() const { return ids_; }
    bool next(std::vector<Datum>& row);

   private:
    friend class Results;
    TableRows(Rows rows, std::vector<std::pair<std::size_t, std::string>> keep, std::vector<std::string> ids);
    Rows rows_;
    std::vector<std::pair<std::size_t, std::string>> keep_;  // the header's index and the column's type
    std::vector<std::string> ids_;
    Row cells_;
  };
  TableRows rows(std::string_view table_id) const;
  Series series(std::string_view signal_id) const;

  std::vector<Event> events() const;
  std::vector<Parameter> parameters() const;
  std::vector<LogLine> log() const;
  std::map<std::string, std::string> check() const;  // every part's hash: "ok", "wrong" or "unchecked"

 private:
  explicit Results(Container c);
  std::vector<std::pair<std::string, std::string>> types(std::string_view table_id) const;
};

// Writes a results file. `manifest` is what the caller gives: the container's keys and [results] with its tables and
// signals, without what the writer adds (each table's `part` and `rows`, a copied source's `sha256`, `bytes` and
// `copied`, the [[part]] list). `created` defaults to now and `origin` to a script in C++.
//
// While it writes, the file is the folder `.<name>.writing/` beside the target, a valid results file a crash leaves
// behind; close() makes the zip and renames it onto the target (Form::folder: the folder form).
class ResultsWriter {
 public:
  ResultsWriter(const std::filesystem::path& target, Value manifest = {}, std::size_t copy_limit = kCopyLimit);

  // A table being written row by row: append(row), a value per column in order; flush() to see it on disk.
  class TableRows {
   public:
    void append(const std::vector<Datum>& row);
    void flush() { out_->flush(); }
    std::int64_t rows() const { return rows_; }

   private:
    friend class ResultsWriter;
    std::string id_;
    std::vector<std::string> ids_, types_;
    std::ofstream* out_ = nullptr;
    std::int64_t rows_ = 0;
  };

  Value& manifest() { return manifest_; }
  TableRows& open_table(const std::string& table_id, const std::vector<std::string>& ids);  // t first
  void table(const std::string& table_id, const std::vector<Column>& columns);              // a whole table, t first
  // A source that made the run (container.md 4.1): its hash and size in its [[source]] (added with `role` when the
  // manifest has none for `path`); plain text is copied in, up to the writer's limit, to `copied` (by default
  // sources/<path>, a package's file under the package's path less .pst).
  void source(const std::string& path, std::string_view data, const std::string& copied = {},
              const std::string& role = {});
  // Any other part, whole: an app's own under extensions/<app>/ (container.md 5.2).
  void add(const std::string& path, std::string_view data, const std::string& type, const std::string& role = {});
  void events(const std::vector<Event>& rows);
  void parameters(const std::vector<Parameter>& rows);  // a value that isn't text is spelt as its type
  void log(const std::vector<LogLine>& rows);
  void close(Form form = Form::zip);
  void abort();

 private:
  Value& table_entry(const std::string& id);
  std::vector<std::string> column_types(const std::string& table_id, const std::vector<std::string>& ids,
                                        const std::vector<Column>* columns);
  Value manifest_;
  std::size_t copy_limit_, copied_ = 0;
  std::unique_ptr<Writer> w_;
  std::map<std::string, std::unique_ptr<TableRows>> tables_;
};

struct ResultsEdit {
  std::optional<std::string> title, description;
  std::optional<std::vector<Value>> views;  // replaces them all
  std::optional<Value> add_view;            // appends one
};
// A results file written again with its title, description or views changed, keeping every part, key and column it
// doesn't know as it was (container.md 5.1).
void rewrite_results(const std::filesystem::path& source, const std::filesystem::path& target, const ResultsEdit& edit,
                     Form form = Form::zip);

// Some of a results file: the paperboat-ui kit's resultsSubset (Export › Results), and Simplicial's Save results.
struct ResultsSubset {
  std::optional<std::vector<std::string>> signals = {};  // the signals kept, by id; nullopt: every one
  std::optional<std::pair<double, double>> range = {};    // the time kept, both ends in; nullopt: the whole run
  std::set<std::string> drop_parameters = {};             // the kinds of parameters.csv's rows left out
};
// `source` written again as `target` with only `subset` of it. A table none of the kept signals is on is left out; a
// kept table keeps t, its kept signals' columns and any column no signal names. With a range, a table keeps its rows in
// it (a `changes` table also the last row before it, the value at its start), events.csv its events in it (and those
// with no time, and the run's stop: how it ended), and [results.run] gets the range as its start and stop. Every other
// part, key and column, known or not, is kept as it was (container.md 5.1). The tables are read and written row by row.
void subset_results(const std::filesystem::path& source, const std::filesystem::path& target,
                    const ResultsSubset& subset, Form form = Form::zip);

}  // namespace paperboat::pbr
