// The canvas a station's handshake leaves (#?): hello, catalog, station.load, variables.load, graph.load, each its own
// WebSocket message. A slow station (01 Smart Thermostat's Python one) lets the page render between them: station.load's
// linked block lands on the canvas before graph.load, and that must not count as the user's work kept over the starter.
import assert from "node:assert/strict";
import { test } from "node:test";
import { initial, reduce, type Action, type EngineState } from "../src/engine.ts";
import { loadCanvas, type Loaded } from "../src/flow/canvasSync.ts";
import { syncLinked, type FlowNode, type Wire } from "../src/flow/flowModel.ts";
import type { BlockDef } from "../src/protocol.ts";

const room: BlockDef = {
  type: "room",
  label: "Room",
  kind: "function",
  linked: true,
  inputs: [{ id: "power", type: "signal" }],
  outputs: [{ id: "t_room", type: "signal" }],
  params: [],
};
const number: BlockDef = {
  type: "number",
  label: "Number",
  kind: "function",
  inputs: [],
  outputs: [{ id: "out", type: "signal" }],
  params: [{ id: "value", type: "number", default: 0 }],
};
const handshake: Action[] = [
  { type: "hello", protocol: "paperboat/0", engine: "01-smart-thermostat-python" },
  {
    type: "catalog",
    blocks: [room, number],
    objects: [{ type: "room", label: "Room", role: "body", props: [], links: [], block: "room" }],
  },
  { type: "station.load", station: { objects: [{ id: "room", type: "room", props: {} }] } },
  { type: "variables.load", variables: [] },
  {
    type: "graph.load",
    graph: {
      nodes: [
        { id: "room", type: "room", pos: [0, 0] },
        { id: "target", type: "number", params: { value: 21 }, pos: [0, 200] },
      ],
      edges: [{ from: ["target", "out"], to: ["room", "power"] }],
    },
  },
] as unknown as Action[];

/** The page's canvas as useCanvasSync keeps it, one render after each message (`together`: messages that share one). */
function settle(messages: Action[][]) {
  let s: EngineState = initial;
  let canvas: Loaded = { engine: "", graph: "", opened: 0, flow: false };
  let nodes: FlowNode[] = [];
  let edges: Wire[] = [];
  let before = s;
  for (const together of messages) {
    for (const m of together) s = reduce(s, m);
    // the effects in their order: linked blocks follow the station, then the canvas loads what the station sent
    if (s.station !== before.station || s.objects !== before.objects || s.blocks !== before.blocks)
      nodes = syncLinked(nodes, s.station, s.objects, s.blocks);
    if (
      s.loaded !== before.loaded ||
      s.opened !== before.opened ||
      s.blocks !== before.blocks ||
      s.engine !== before.engine
    ) {
      const r = loadCanvas(canvas, { nodes, edges }, s);
      if (!r.keep) ({ nodes, edges, canvas } = r);
    }
    before = s;
  }
  return { nodes, edges };
}

test("the starter fills the canvas when the page renders between the handshake's messages", () => {
  const { nodes, edges } = settle(handshake.map((m) => [m]));
  assert.deepEqual(nodes.map((n) => n.id).sort(), ["room", "target"]);
  assert.equal(edges.length, 1);
});

test("the starter fills the canvas when the handshake comes in one render", () => {
  const { nodes, edges } = settle([handshake]);
  assert.deepEqual(nodes.map((n) => n.id).sort(), ["room", "target"]);
  assert.equal(edges.length, 1);
});

test("the user's changes after the starter stay when the same station loads it again", () => {
  let s: EngineState = initial;
  for (const m of handshake) s = reduce(s, m);
  const first = loadCanvas({ engine: "", graph: "", opened: 0, flow: false }, { nodes: [], edges: [] }, s);
  assert.equal(first.keep, false);
  if (first.keep) return;
  const edited = { nodes: first.nodes.filter((n) => n.id !== "target"), edges: [] };
  const again = reduce(s, handshake[4]);
  assert.equal(loadCanvas(first.canvas, edited, again).keep, true);
});
