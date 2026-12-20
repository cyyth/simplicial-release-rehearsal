#include "domain/probe.hpp"

#include <algorithm>
#include <memory>
#include <vector>

#include <paperboat/toolkit/series_data.hpp>

namespace probes {
namespace {

namespace tk = paperboat::toolkit;

double sample_at(const std::vector<double>& times, const std::vector<double>& values, bool hold, double t) {
  if (times.empty()) return 0.0;
  const auto right = std::upper_bound(times.begin(), times.end(), t);
  if (right == times.begin()) return values.front();
  const std::size_t left_index = static_cast<std::size_t>(right - times.begin() - 1);
  if (right == times.end() || hold) return values[left_index];
  const std::size_t right_index = left_index + 1;
  const double span = times[right_index] - times[left_index];
  if (span == 0.0) return values[right_index];
  const double fraction = (t - times[left_index]) / span;
  return values[left_index] + fraction * (values[right_index] - values[left_index]);
}

class Probe final : public paperboat::Block, public tk::SeriesSource {
 public:
  tk::Values step(const paperboat::Context& ctx, const tk::Values&) override {
    std::vector<double> first_column;
    first_column.reserve(data_.times.size());
    for (std::size_t row = 0; row < data_.times.size(); ++row) first_column.push_back(data_.values[row * 2]);
    return {{"y", sample_at(data_.times, first_column, data_.hold, ctx.t)}};
  }
  bool stateless() const override { return true; }
  double next_breakpoint(double t) const override {
    const auto it = std::upper_bound(data_.times.begin(), data_.times.end(), t);
    return it == data_.times.end() ? tk::Block::next_breakpoint(t) : *it;
  }
  std::size_t data_columns() const override { return 2; }
  void set_data(tk::SeriesData data) override { data_ = std::move(data); }

 private:
  tk::SeriesData data_;
};

}  // namespace

void add_blocks(paperboat::Registry& registry) {
  paperboat::Template probe;
  probe.name = "base/probe";
  probe.def.type = "probe";
  probe.def.label = "Page data probe";
  probe.def.kind = paperboat::Kind::Source;
  probe.def.outputs = {{"y"}};
  probe.def.sample_time = "continuous";
  probe.make = [](const paperboat::Values&, const paperboat::Config&) { return std::make_unique<Probe>(); };
  registry.add(std::move(probe));
}

}  // namespace probes
