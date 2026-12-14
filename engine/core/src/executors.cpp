// The core's run styles (executor.hpp): clock, once and steps.

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "paperboat/core/executor.hpp"
#include "paperboat/toolkit/number.hpp"

namespace paperboat::core {
namespace {

constexpr int kMaxHops = 100;  // instant blocks one path passes in a clock step: more is a loop

// A Signal flow on a clock: every block once per step, for the run's duration. The step is the
// clock step, or, once a station object's solver is adaptive (rk45, cvode, ida), the step that
// solver takes under its tolerances (Run::next_step): the run's samples are its accepted steps.
class Clock final : public Executor {
 public:
  std::string execute(Run& run) override {
    ClockSteps steps(run);
    do {
      if (run.cancelled()) return "cancelled";
    } while (steps.step());
    return "done";
  }
};

// A Signal flow evaluated once: a build, a query, a geometry.
class Once final : public Executor {
 public:
  std::string execute(Run& run) override {
    run.at_time(0);
    // Every block queued first, then block by block, each reported running then done (cached:
    // reused from an earlier run): a long pipeline shows where it is and what is still to come,
    // and a cancel stops it between two blocks.
    for (const auto& id : run.graph().order) run.node_state(id, "queued");
    Samples samples;
    for (const auto& id : run.graph().order) {
      if (run.cancelled()) return "cancelled";
      for (auto& sample : run.evaluate(id)) samples.push_back(std::move(sample));
    }
    run.emit_samples(samples);
    run.emit(run.scene(true));
    std::string what = "evaluated " + toolkit::integer_text(run.graph().order.size()) + " blocks";
    if (run.reused() > 0) what += " (" + toolkit::integer_text(run.reused()) + " reused from an earlier run)";
    run.log("info", what);
    return "done";
  }
};

// A Step flow: hats start paths; each path is at one block; a block another path is in
// makes it wait, unless several may be in it (Join); Stop ends everything.
class Steps final : public Executor {
 public:
  std::string execute(Run& run) override {
    auto& g = run.graph();
    auto& ctx = run.context();
    const auto& s = run.settings();
    if (g.hats.empty()) throw GraphError("a Step flow needs a Start or When block");
    const bool listens =
        std::ranges::any_of(g.hats, [&](const std::string& h) { return g.nodes.at(h).step->may_start(); });
    char what[96];
    if (s.duration > 0) {
      std::snprintf(what, sizeof what, "running; hats listen until Cancel, Stop or %s s",
                    toolkit::number_text(s.duration).c_str());
    } else {
      std::snprintf(what, sizeof what, "running; hats listen until Cancel or Stop");
    }
    run.log("info", listens ? what : "running");

    struct Path {
      std::string at;
      bool entered = false;
      std::string hat;
    };
    std::vector<Path> paths;
    std::set<std::string> busy;
    std::optional<std::string> stopped;

    double t = 0, framed = 0;
    bool fixed = true;  // every step so far the clock step: t is k·dt, as it always was
    for (int k = 0;; ++k) {
      if (run.cancelled()) return "cancelled";
      run.at_time(t);
      const Samples& samples = run.pass();  // the run's buffer: good until the next pass

      // Whether a path other than paths[skip] is in block `at`.
      auto others_in = [&](const std::string& at, std::size_t skip) {
        for (std::size_t j = 0; j < paths.size(); ++j)
          if (j != skip && paths[j].entered && paths[j].at == at) return true;
        return false;
      };
      // A path leaves the block it is in.
      auto leave = [&](const Path& path, std::size_t i) {
        if (!g.nodes.at(path.at).step->shared()) busy.erase(path.at);
        if (!others_in(path.at, i)) run.node_state(path.at, "done");
      };

      for (const auto& h : g.hats) {  // a hat restarts its running path only if it says so
        auto& hat = g.nodes.at(h);
        if (hat.commented && hat.comment_mode == "out") continue;
        const auto call = run.calling(h);
        const auto out = hat.step->tick(ctx, run.inputs_of(hat));
        auto next = g.nexts.find({h, out});
        if (out.empty() || next == g.nexts.end()) continue;
        auto running = std::ranges::find(paths, h, &Path::hat);
        if (running == paths.end()) {
          paths.push_back({.at = next->second, .entered = false, .hat = h});
        } else if (hat.step->restarts()) {
          if (running->entered) leave(*running, static_cast<std::size_t>(running - paths.begin()));
          *running = {.at = next->second, .entered = false, .hat = h};
        }
      }

      for (std::size_t i = 0; i < paths.size() && !stopped;) {
        auto& path = paths[i];
        bool ended = false;
        int hops = 0;
        for (; hops < kMaxHops; ++hops) {
          auto& node = g.nodes.at(path.at);
          const std::string here = path.at;  // path.at changes when the path moves on
          const auto call = run.calling(here);
          if (node.commented && node.comment_mode == "out") {
            ended = true;
            break;
          }
          if (node.commented && node.comment_mode == "through") {
            std::string step_out = "next";
            for (const auto& p : node.def.outputs) {
              if (p.type == "step") {
                step_out = p.id;
                break;
              }
            }
            auto next = g.nexts.find({path.at, step_out});
            if (next == g.nexts.end()) {
              ended = true;
              break;
            }
            path = {.at = next->second, .entered = false, .hat = path.hat};
            continue;
          }
          if (!path.entered) {
            if (!node.step->shared()) {  // a path reaching a block another path is in waits
              if (busy.contains(path.at)) break;
              busy.insert(path.at);
            }
            node.step->enter(ctx, run.inputs_of(node));
            path.entered = true;
            run.node_state(path.at, "running");
            if (node.step->ends_run()) {
              stopped = path.at;
              break;
            }
          }
          const auto out = node.step->tick(ctx, run.inputs_of(node));
          run.store_step_outputs(here);  // blocks further on read them in this clock step
          if (out.empty()) break;
          leave(path, i);
          auto next = g.nexts.find({path.at, out});
          if (next == g.nexts.end()) {
            ended = true;
            break;
          }
          path = {.at = next->second, .entered = false, .hat = path.hat};
        }
        if (hops == kMaxHops)
          throw GraphError(path.at, "a path went round a loop at " + path.at + " without a block that takes time");
        if (ended) paths.erase(paths.begin() + static_cast<std::ptrdiff_t>(i));
        else ++i;
      }

      run.store_step_outputs();
      // the next step: the clock's, ending at a story's end (its seconds) or sooner at an event (an until)
      run.context().dt = run.story_step(t);
      const auto domain_ended = run.advance();
      const double taken = run.context().dt;
      fixed = fixed && taken == s.dt;
      const bool over =
          stopped || domain_ended || (paths.empty() && std::ranges::none_of(g.hats, [&](const std::string& h) {
                                        return g.nodes.at(h).step->may_start();
                                      }));
      // How far through its time limit: the run may end sooner (Stop, every path ended).
      const auto progress = s.duration > 0 ? std::optional(std::min(1.0, t / s.duration)) : std::nullopt;
      // a frame every emit_every clock steps, or that much sim time once events set the steps
      if ((fixed ? k % s.emit_every == 0 : t - framed >= s.emit_every * s.dt - 1e-9) || over) {
        run.frame(samples, progress);
        framed = t;
      }
      char at[64];
      if (std::isnan(t)) std::snprintf(at, sizeof at, " at t = nan s");
      else std::snprintf(at, sizeof at, " at t = %.2f s", t);  // nan-ok: NaN handled above
      if (stopped) {
        run.log("info", "stopped by " + *stopped + at);
        break;
      }
      if (domain_ended) {
        run.log("warn", *domain_ended);
        break;
      }
      if (over) {
        run.log("info", std::string("every path ended") + at);
        break;
      }
      if (s.duration > 0 && t >= s.duration - 1e-9 * std::max(1.0, s.duration)) {
        char limit[64];
        std::snprintf(limit, sizeof limit, "stopped after %s s", toolkit::number_text(s.duration).c_str());
        run.log("info", limit);
        break;
      }
      t = fixed ? (k + 1) * s.dt : t + taken;
    }
    return "done";
  }
};

}  // namespace

ClockSteps::ClockSteps(Run& run) : run_(run) {
  const auto& s = run.settings();
  char what[96];
  if (s.duration <= 0)
    std::snprintf(what, sizeof what, "running %zu blocks on %zu station objects indefinitely", run.graph().order.size(),
                  run.station().size());
  else
    std::snprintf(what, sizeof what, "running %zu blocks on %zu station objects for %s s", run.graph().order.size(),
                  run.station().size(), toolkit::number_text(s.duration).c_str());
  run.log("info", what);
  steps_ = s.duration > 0 ? static_cast<int>(std::lround(s.duration / s.dt)) : 0;
  eps_ = 1e-9 * std::max(1.0, s.duration);
}

bool ClockSteps::step() {
  if (over_) return false;
  const auto& s = run_.settings();
  const double h = run_.next_step(t_, s.duration > 0 ? s.duration - t_ : 0);
  fixed_ = fixed_ && h == s.dt;
  run_.at_time(t_);
  const Samples& samples = run_.pass();  // blocks see dt as the step since the last pass; the run's buffer
  if (on_pass) on_pass();
  run_.context().dt = h;                // the step the station objects now take
  const auto ended = run_.advance();
  const double taken = run_.context().dt;  // an event (a zero crossing) may end it sooner (#114)
  fixed_ = fixed_ && taken == s.dt;
  const bool last = s.duration > 0 && (fixed_ ? k_ == steps_ : t_ >= s.duration - eps_);
  const auto progress = s.duration > 0 ? std::optional(last ? 1.0 : std::min(1.0, t_ / s.duration)) : std::nullopt;
  // a frame every emit_every clock steps, or that much sim time when a solver sets the steps
  const bool due = fixed_ ? k_ % s.emit_every == 0 : t_ - framed_ >= s.emit_every * s.dt - eps_;
  if (due || last || ended) {
    run_.frame(samples, progress);
    framed_ = t_;
  }
  if (ended) run_.log("warn", *ended);
  if (ended || last) {
    over_ = true;
    return false;
  }
  t_ = fixed_ ? (k_ + 1) * s.dt : t_ + taken;
  ++k_;
  return true;
}

std::unique_ptr<Executor> clock_executor() { return std::make_unique<Clock>(); }
std::unique_ptr<Executor> once_executor() { return std::make_unique<Once>(); }
std::unique_ptr<Executor> step_executor() { return std::make_unique<Steps>(); }

std::unique_ptr<Executor> default_executor(const Graph& graph, const RunSettings& settings) {
  if (graph.has_steps) return step_executor();  // a Step flow (or stories) needs the clock
  return settings.mode == RunSettings::Mode::Once ? once_executor() : clock_executor();
}

}  // namespace paperboat::core
