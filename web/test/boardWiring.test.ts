// The Board's side of the Flow: one instrument per monitor block (a card on the kit's Board), what feeds it, and what
// + tap offers.
import assert from "node:assert/strict";
import { test } from "node:test";
import { arrange } from "@paperboatlab/ui/board";
import { monitorIdsOf, monitorsOf, readoutsOf, tapsOf } from "../src/board/boardWiring.ts";
import { registerInstrument } from "../src/board/host.ts";
import { makeNode, makeWire } from "../src/flow/flowModel.ts";
import type { BlockDef } from "../src/protocol.ts";

const plant: BlockDef = {
  type: "plant",
  label: "Plant",
  kind: "source",
  inputs: [],
  params: [],
  outputs: [
    { id: "theta", type: "signal", unit: "rad" },
    { id: "go", type: "step" },
  ],
};
const display: BlockDef = {
  type: "display",
  label: "Display",
  kind: "monitor",
  instrument: "display",
  inputs: [{ id: "in", type: "signal" }],
  outputs: [],
  params: [],
};
const graph: BlockDef = { ...display, type: "graph", instrument: undefined };

test("every monitor block is an instrument, with its kind, its toolkit's size and what is wired in", () => {
  registerInstrument("display", () => null, { size: "compact", order: 0 });
  const nodes = [makeNode(plant, "cart", 0, 0), makeNode(display, "theta", 300, 0), makeNode(graph, "plot", 300, 200)];
  const edges = [makeWire({ source: "cart", sourceHandle: "theta", target: "theta", targetHandle: "in" }, "signal")];
  const m = monitorsOf(nodes, edges);
  assert.deepEqual(Object.keys(m), ["theta", "plot"]);
  assert.deepEqual(m.theta, {
    kind: "display",
    params: {},
    size: "compact",
    order: 0,
    x: 300,
    y: 0,
    inputs: ["in"],
    sources: { in: { label: "cart.theta", unit: "rad" } },
  });
  assert.equal(m.plot.kind, "graph", "a monitor that names no instrument is a graph");
  // its palette group, the toolkit package it comes from: the Board names that toolkit when its face is missing (paperboat#452)
  const view: BlockDef = { ...display, type: "view", instrument: "image", group: "opencv" };
  assert.equal(monitorsOf([makeNode(view, "cam", 0, 0)], []).cam.group, "opencv");
  assert.deepEqual(
    tapsOf(nodes).map((t) => t.label),
    ["cart.theta"],
    "a tap offers outputs that carry numbers, not step ports",
  );
});

test("the monitors are the kit Board's cards: their toolkit's size, order and corner, then the Flow's left to right", () => {
  registerInstrument("display", () => null, { size: "compact", order: 0 });
  registerInstrument("scope", () => null, { size: "large", order: 2, resizable: true });
  const scope: BlockDef = { ...display, type: "scope", instrument: "scope" };
  const nodes = [
    makeNode(plant, "cart", 0, 0),
    makeNode(scope, "scope", 100, 0),
    makeNode(display, "speed", 500, 0),
    makeNode(display, "angle", 300, 200),
    makeNode(graph, "plot", 200, 0),
  ];
  const monitors = monitorsOf(nodes, []);
  assert.deepEqual(monitors.scope.resizable, true, "a toolkit's resizable instrument takes any span");
  assert.equal(monitors.speed.resizable, undefined);
  const a = arrange(monitors, undefined, 6);
  // the readouts first (order 0), left to right on the Flow; then the Scope (L) and the Graph (M), left to right
  assert.deepEqual(
    a.instruments.map((p) => [p.block, p.size, p.col, p.row]),
    [
      ["angle", "compact", 0, 0],
      ["speed", "compact", 1, 0],
      ["scope", "large", 2, 0],
      ["plot", "normal", 4, 0],
    ],
  );
  // moving a block on the Flow moves its instrument in the automatic order
  const moved = monitorsOf(
    nodes.map((n) => (n.id === "speed" ? { ...n, position: { x: 0, y: 0 } } : n)),
    [],
  );
  assert.deepEqual(
    arrange(moved, undefined, 6)
      .instruments.slice(0, 2)
      .map((p) => p.block),
    ["speed", "angle"],
  );
});

test("the hidden Board's readouts: the latest number of each one-input monitor, with its unit, four at most", () => {
  const one = (unit?: string) => ({
    kind: "display",
    x: 0,
    y: 0,
    inputs: ["in"],
    sources: { in: { label: "a.y", unit } },
  });
  const monitors = {
    a: one("rad"),
    b: one(),
    two: { ...one(), inputs: ["in", "in2"] },
    none: { kind: "display", x: 0, y: 0 },
    text: one(),
    c: one(),
    d: one(),
    e: one(),
  };
  const latest = { a: 1.5, b: 2, two: 3, none: 4, text: "hi", c: 5, d: 6, e: 7 };
  assert.deepEqual(readoutsOf(monitors, latest), [
    ["a", 1.5, "rad"],
    ["b", 2, undefined],
    ["c", 5, undefined],
    ["d", 6, undefined],
  ]);
  assert.deepEqual(readoutsOf(monitors, {}), []);
});

test("a saved flow's monitors are the blocks whose type is one, before its canvas exists", () => {
  const graph = {
    nodes: [
      { id: "p", type: "plant" },
      { id: "shown", type: "display" },
      { id: "lost", type: "no-such-block" },
      { id: "other", type: "display" },
    ],
    edges: [],
  };
  assert.deepEqual(monitorIdsOf(graph, [plant, display]), ["shown", "other"]);
  assert.deepEqual(monitorIdsOf(graph, []), [], "a catalogue without them knows none");
});
