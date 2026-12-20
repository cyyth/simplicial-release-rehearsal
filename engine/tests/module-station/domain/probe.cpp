#include "domain/probe.hpp"

#include <algorithm>
#include <memory>
#include <vector>

#include <paperboat/toolkit/series_data.hpp>

#include "../../../toolkit/src/base/series_shared.hpp"

namespace probes {
namespace {

namespace tk = paperboat::toolkit;

class Probe final : public paperboat::Block, public tk::SeriesSource {
 public:
  tk::Values step(const paperboat::Context& ctx, const tk::Values&) override {
    std::vector<double> first_column;
    first_column.reserve(data_.times.size());
    for (std::size_t row = 0; row < data_.times.size(); ++row) first_column.push_back(data_.values[row * 2]);
    return {{"y", tk::table_at<tk::TableUse::Series>(data_.times, first_column, data_.hold, ctx.t)}};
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
