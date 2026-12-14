#pragma once

#include <cstdint>

// A flow graph from the protocol's JSON, checked against a catalog and prepared to run:
// signal blocks sorted, step blocks wired into paths.

#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <algorithm>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "paperboat/core/station.hpp"

namespace paperboat::toolkit {
class Model;  // model.hpp
class NumericModel;
}

namespace paperboat::core {

using PortRef = std::pair<std::string, std::string>;  // (node id, port id)

struct Loop;

struct Node {
  std::string id;
  const toolkit::CatalogEntry* entry = nullptr;
  toolkit::BlockDef def = {};                 // its entry's, in the form it is in (a magic block)
  std::unique_ptr<toolkit::Block> block;      // signal blocks (none for monitors)
  std::unique_ptr<toolkit::Step> step;        // step blocks
  toolkit::StationObject* object = nullptr;   // linked blocks: the station object they act on
  const toolkit::Model* model = nullptr;      // ... when it is a Model: its outputs are outputs(t, x, in) (#256)
  const toolkit::NumericModel* numeric_model = nullptr;  // ... and a Model of numbers: outputs_into (#258)
  std::unique_ptr<toolkit::Block> monitor;    // monitors that convert what they show
  toolkit::Values params = {};                // what it was made with, to make it again
  toolkit::Config text = {};
  // An elementwise block fed a vector runs as lanes (toolkit::make_lanes): how many (0: the
  // length is known only at run time). Unset: it runs as itself, on numbers.
  std::optional<std::size_t> lanes = {};
  bool commented = false;
  std::string comment_mode = "out";  // "out" (omitted from execution) or "through" (bypassed)
  std::string comment = {};          // user notes or documentation
  bool in_loop = false;              // one of an algebraic loop's blocks (Graph::loops)
  // Its wiring, resolved once when a run starts (Run::plan, #126), so a step looks nothing up by name:
  // its outputs, each wired input's source, the algebraic loop solved before it, and its inputs' buffer.
  // A wire keeps where it read last (#258): its source's value and its own place in `in`, good while the run's
  // outputs keep their shape (Run::outputs_shape_, bumped when a node's output ports change).
  struct Wired {
    const toolkit::PortDef* port;
    const toolkit::Values* from;
    std::string from_port;
    bool checked = false;  // its port takes a vector, a matrix or points: each value is checked
    std::size_t index = 0;  // its port's place in the node's inputs
    mutable std::uint64_t shape = 0;  // the outputs' shape `value` was found in; 0: not looked up
    mutable const toolkit::Value* value = nullptr;  // null: its source gives no such output
    mutable toolkit::Value* slot = nullptr;  // its place in `in`; null: not there
    // Its source's output as a slot of the run's (#258, E1b; Run::plan): read there, not in `from`. 0: in `from`.
    const Node* source = nullptr;
    std::uint32_t source_slot = 0;
  };
  // Its outputs as Values. A numeric node in a clock run (out_slot, below) now keeps its outputs in the run's slots
  // instead: `out` holds them only when it mirrors them, so a host reads a node's outputs through Run::outputs_of.
  toolkit::Values* out = nullptr;
  std::vector<Wired> wired = {};
  const Loop* loop = nullptr;
  mutable toolkit::Values in = {};
  // What it samples, for a monitor or a block with an instrument (#258): its first series (Sample::series; input i of
  // a monitor that samples per input is series + i), and the output port wired into each of its inputs (null:
  // unwired), for a vector's component names.
  std::uint32_t series = 0;
  std::vector<const toolkit::PortDef*> sources = {};
  // Its sample time in a run, resolved once (Run::sample_times, #126): at the clock's hits only, or at a rate of
  // its own (rate_period > 0) with the time of its last hit.
  bool on_clock = false;
  double rate_period = 0, rate_offset = 0;
  std::optional<double> last_hit = {};
  // numeric_of's cache: the block it looked at, and that block as a NumericBlock (null: not one)
  const toolkit::Block* numeric_for = nullptr;
  toolkit::NumericBlock* numeric = nullptr;
  // A numeric block's numbers (Run::numbers_in, Run::put_numbers): its inputs and outputs in port order, and where
  // each output lives in `out`, good while the outputs keep their shape `out_shape`.
  mutable std::vector<double> x = {}, y = {};
  std::vector<toolkit::Value*> out_slots = {};
  std::uint64_t out_shape = 0;
  // The pass on slots (#258, E1b; Run::plan, a clock run without a Step flow): a numeric block's or a numeric Model's
  // outputs live in the run's one buffer of doubles, from `out_slot` (0: not there, its outputs are `out` alone),
  // `written` once it gave them. `mirror`: they are written into `out` too, for a reader of Values (a monitor, a
  // Values block). A numeric node's inputs: `in_slots` (by port; 0, the run's zero, unwired) once every source gave
  // its outputs (`in_ready`, with the wired mask `in_mask`), read in place from `in_run` when they are one run of slots.
  std::uint32_t out_slot = 0;
  bool written = false;
  bool mirror = true;
  bool in_slotted = false;  // every wired input reads a slot
  mutable bool in_ready = false;
  mutable std::uint64_t in_mask = 0;
  std::uint32_t in_run = 0;
  std::vector<std::uint32_t> in_slots = {};
  // A monitor that shows its `in` as it comes, from a slot (Run::plan_slots): sampled there, no Values read
  const Wired* sample_wire = nullptr;
};

// A fresh instance of a signal block `node` (as it was made: lanes, if it runs as lanes), a NumericBlock's ports set
// from the node's BlockDef (#258).
std::unique_ptr<toolkit::Block> make_block(const Node& node);
// `node`'s block as a NumericBlock (#258), its ports set from the node's BlockDef; null for any other block. Cached
// on the node for the block it was asked for, so a block made again is looked at again.
toolkit::NumericBlock* numeric_of_uncached(Node& node);
inline toolkit::NumericBlock* numeric_of(Node& node) {
  return node.numeric_for == node.block.get() && node.block ? node.numeric : numeric_of_uncached(node);
}

// A story group's step: when a path arrives it runs the story's blocks (`pass`, set by the run) at
// every step of the run for `seconds` (0: once), then leaves by "next" exactly `seconds` after it arrived
// (the run's steps stop there, ends_at); the run's solver integrates the story's continuous blocks only
// while it is active (#126). With its `until` input wired it leaves as soon as `until` is positive after
// a pass (an event: the run ends a step where it turns, and the story leaves there), and `seconds` is a
// time limit (0: none). Their outputs keep their last values, so what comes after reads the story's results, except
// those the group releases (`on_leave` drops them).
class StoryStep final : public toolkit::Step {
 public:
  StoryStep(double seconds, bool until) : seconds_(seconds), until_(until) {}
  std::function<void()> pass;
  std::function<void()> on_enter;  // set by the run for a story that starts afresh
  std::function<void()> on_leave;  // set by the run for a story that releases outputs
  std::function<double()> until_now;  // its `until` input after a pass (set by the run); else as the tick had it
  void enter(const toolkit::Context& ctx, const toolkit::Values&) override {
    entered_ = ctx.t;
    active_ = true;
    if (on_enter) on_enter();
  }
  std::string tick(const toolkit::Context& ctx, const toolkit::Values& in) override {
    // its time is up: it leaves at its end, exactly (it ran a pass at every step before)
    bool done = seconds_ > 0 && ctx.t - entered_ >= seconds_ - 1e-9 * std::max(1.0, seconds_);
    if (!done) {
      if (pass) pass();
      done = until_ ? (until_now ? until_now() : toolkit::get_or(in, "until")) > 0 : seconds_ <= 0;  // seconds 0: once
    }
    if (done) {
      active_ = false;
      if (on_leave) on_leave();
    }
    return done ? "next" : "";
  }
  // A path is at it (its continuous states are integrated; else they hold).
  bool active() const { return active_; }
  // While active, the time its `seconds` end: a step of the run ends there.
  std::optional<double> ends_at() const {
    return active_ && seconds_ > 0 ? std::optional(entered_ + seconds_) : std::nullopt;
  }
  bool until() const { return until_; }

 private:
  double seconds_;
  bool until_;  // its `until` input is wired
  double entered_ = 0;
  bool active_ = false;
};

// A story group: blocks that run as one step of a Step flow (see StoryStep).
struct Story {
  std::vector<std::string> order;  // its blocks, dependencies first
  StoryStep* step = nullptr;  // owned by its node
  bool reset = false;  // params.reset: its blocks start afresh each time a path arrives
  std::vector<PortRef> release;  // outputs that read as unwired once the path leaves
};

// An algebraic loop: blocks with feedthrough wired in a cycle. Each pass the run solves for the
// `torn` outputs (x = what the blocks give back for x), then runs `blocks` once in this order.
struct Loop {
  std::vector<std::string> blocks;  // in the order they run once `torn` is known
  std::vector<PortRef> torn;  // outputs read before the blocks that give them have run
};

struct Graph {
  std::map<std::string, Node, std::less<>> nodes;
  std::vector<std::string> order;  // signal blocks outside stories, dependencies first
  std::map<PortRef, PortRef> wires;  // signal input → the output feeding it
  std::map<PortRef, std::string> nexts;  // step output → the block it leads to
  std::vector<std::string> hats;  // step blocks with no step input (Start, When)
  bool has_steps = false;  // a Step flow
  std::map<std::string, Story, std::less<>> stories;  // by group id (also its node's id)
  std::map<std::string, std::string> story_of;  // block id → its story's id
  std::deque<toolkit::CatalogEntry> own;  // definitions the graph makes (a story's node)
  std::map<std::string, Loop, std::less<>> loops;  // algebraic loops, by their first block's id
};

// Check `graph` against the catalog and the station; make its blocks. `groups` (optional):
// a "visual" group only tidies the canvas and changes nothing here; a "story" group
// becomes one step node (same id as the group, step ports in → next and a signal input
// `until`, params `seconds` and `reset`) whose blocks run only while a path is at it;
// its `release` lists outputs ([node, port]) that drop when the path leaves.
// The graph's `flow`, if given, is its sheet's flow type: each block must work in it (a story's
// blocks in a Signal flow; toolkit::flow_mismatch).
// Wires must join ports of one type (step, signal, image…); a step output leads to one block;
// a cycle of signal wires through blocks with feedthrough (an algebraic loop; wires into linked
// blocks, steps and blocks without feedthrough don't count) becomes a Loop the run solves.
// Throws GraphError.
Graph prepare_graph(const json& graph, const toolkit::Catalog& catalog, StationObjects& station);

}  // namespace paperboat::core
