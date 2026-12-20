// A station's own page (page.hpp): what the Station page asks of a station, computed by the station's code in this
// process. In the run core, so a station module (ABI 2, paperboat#301) answers its host with the same code.
#include "paperboat/core/page.hpp"

#include <utility>

#include <paperboat/toolkit/descriptor.hpp>
#include <paperboat/toolkit/variables.hpp>

#include "paperboat/core/cache.hpp"
#include "paperboat/core/station.hpp"

namespace paperboat::core {

namespace {

class NativePage final : public Page {
 public:
  explicit NativePage(const Station& station) : spec_(station) {
    const auto& c = *station.catalog;
    info_ = {.engine = station.engine,
             .domain = c.domain,
             .dir = c.dir,
             .station_page = c.station_page,
             .run = station.run,
             .missing_imports = c.missing_imports,
             .station = c.station.empty() ? json() : json::parse(c.station),
             .variables = c.variables.empty() ? json::array() : json::parse(c.variables),
             .initial_psf = station.initial_psf,
             .initial_psf_name = station.initial_psf_name,
             .opened_folder = station.opened_folder};
  }

  const PageInfo& info() const override { return info_; }

  PageHello hello() override {
    const auto& c = *spec_.catalog;
    json view = {{"view", c.station_view}};
    if (!c.station_page.empty()) view["page"] = "/" + c.station_page;  // on this port, over HTTP
    if (!c.station_visible) view["visible"] = false;
    if (c.station_view == "scene") view["orientation"] = c.station_orientation;
    return {.station_view = std::move(view),
            .flows = c.flows,
            .catalog = json::parse(toolkit::catalog_message(c)),
            .graph = json::parse(c.graph)};
  }

  std::vector<json> show(const json& station, const json& variables, bool report) override {
    std::vector<json> out;
    try {
      const toolkit::Variables vars(variables);
      if (report) out.push_back({{"type", "variables.values"}, {"values", vars.values()}});
      const auto objects = make_station(toolkit::resolve_station(station, *spec_.catalog, vars), *spec_.catalog);
      const auto state = spec_.state ? spec_.state() : nullptr;
      out.push_back(scene_message(objects, state.get(), spec_.view));
    } catch (const toolkit::VariableError& err) {
      throw PageError(PageError::Kind::variables, err.what(), err.where);
    } catch (const std::exception& err) {
      throw PageError(PageError::Kind::station, err.what());
    }
    return out;
  }

  json values(const json& variables) override {
    try {
      return toolkit::Variables(variables).values();
    } catch (const toolkit::VariableError& err) {
      throw PageError(PageError::Kind::variables, err.what(), err.where);
    }
  }

  json analyse(const json& request, const json& station, const json& variables) override {
    return core::analyse(request, spec_, station, variables);
  }

  FlowStart flow_start(const json& psf) override { return core::flow_start(*spec_.catalog, psf); }

  std::string run(const std::string& id, const json& graph, const json& station, const json& variables,
                  const json& settings, const Emit& emit, const Records& records, const LiveRun& live,
                  const std::stop_token& stop) override {
    return run_with_data(id, graph, station, variables, settings, emit, records, live, stop, {});
  }

  std::string run_with_data(const std::string& id, const json& graph, const json& station, const json& variables,
                            const json& settings, const Emit& emit, const Records& records, const LiveRun& live,
                            const std::stop_token& stop, std::vector<SeriesInput> series) override {
    struct ClearDataCache {
      RunCache& cache;
      bool active;
      ~ClearDataCache() {
        if (active) cache.clear();
      }
    } clear{cache_, !series.empty()};
    if (!series.empty()) cache_.clear();
    RunCache* cache = series.empty() ? &cache_ : nullptr;
    if (live.paced)
      return core::run(id, graph, station, spec_, emit, live.keys, stop, settings, variables, live.tune, live.speed,
                       cache, records, std::move(series));
    Station headless = spec_;
    headless.run.real_time = false;
    return core::run(id, graph, station, headless, emit, live.keys, stop, settings, variables, live.tune, live.speed,
                     cache, records, std::move(series));
  }

 private:
  const Station& spec_;
  PageInfo info_;
  RunCache cache_;  // what runs that evaluate once keep for the next run of this session
};

}  // namespace

std::string Page::run_with_data(const std::string& id, const json& graph, const json& station, const json& variables,
                                const json& settings, const Emit& emit, const Records& records, const LiveRun& live,
                                const std::stop_token& stop, std::vector<SeriesInput> series) {
  if (!series.empty()) throw std::invalid_argument("this page cannot execute staged series data");
  return run(id, graph, station, variables, settings, emit, records, live, stop);
}

std::unique_ptr<Page> native_page(const Station& station) { return std::make_unique<NativePage>(station); }

}  // namespace paperboat::core
