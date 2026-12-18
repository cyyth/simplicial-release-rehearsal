import { strict as assert } from "node:assert";
import { test } from "node:test";
import { applyEdit, FlowHistory, flowAdapter, topology, wireId } from "../src/flow/liveGraph.ts";
import type { Graph, GraphEdge } from "../src/protocol.ts";

const first: GraphEdge = { from: ["a", "y"], to: ["b", "u"], points: [[5, 15]] };
const base: Graph = {
  nodes: [
    { id: "a", type: "source", pos: [0, 0], params: { x: 1, y: 1 }, comment: "note", rotation: 90 },
    { id: "b", type: "target", pos: [200, 30] },
  ],
  edges: [first],
};
const moved: Graph = { ...base, nodes: [{ ...base.nodes[0], pos: [120, 45] }, base.nodes[1]] };
const edited: Graph = { ...base, nodes: [{ ...base.nodes[0], params: { x: 2, y: 1 } }, base.nodes[1]] };
const deleted: Graph = { nodes: [base.nodes[1]], edges: [] };

test("rebase a move and a parameter change in either order and undo only this window", () => {
  const adapter = flowAdapter(topology, (e) => assert.fail(String(e)));
  const local = { before: base, after: moved };
  const peer = { before: base, after: edited };
  const [ours, theirs] = adapter.rebase(local, peer);
  const current = adapter.apply(moved, theirs, "peer");
  assert.deepEqual(current, adapter.apply(edited, ours, "local"));
  assert.deepEqual(current.nodes[0], { ...edited.nodes[0], pos: [120, 45] });
  const history = new FlowHistory();
  history.add(local);
  history.peer(current);
  assert.deepEqual(history.step(current, false, topology)?.after, edited);
  assert.deepEqual(history.step(edited, true, topology)?.after, current);
  history.peer(edited);
  history.peer(current);
  assert.equal(history.step(current, false, topology), null);
});

test("parameter identity and wire identity include both ports, bends and linked subsystems survive", () => {
  const linked: Graph = {
    ...base,
    nodes: [{ ...base.nodes[0], params: { x: 1, y: 8 } }, base.nodes[1]],
    edges: [...base.edges, { from: ["a", "z"], to: ["b", "v"] }, { from: ["link/inner", "y"], to: ["b", "w"] }],
    groups: [{ id: "link", kind: "subsystem", source: { path: "control.pss", name: "control" }, nodes: [] }],
  };
  const next = applyEdit({ before: base, after: edited }, linked);
  assert.deepEqual(next.nodes[0].params, { x: 2, y: 8 });
  assert.deepEqual(next.groups, linked.groups);
  assert.deepEqual(next.edges, linked.edges);
  assert.notEqual(wireId(next.edges[0]), wireId(next.edges[1]));
  const disconnected = applyEdit({ before: base, after: { ...base, edges: [] } }, linked);
  assert.deepEqual(disconnected.edges, linked.edges.slice(1));
});

test("stale deletes, conflicting moves and connecting to a deleted block fail atomically", () => {
  const wire: GraphEdge = { from: ["a", "y"], to: ["b", "other"] };
  const connected = { ...base, edges: [first, wire] };
  assert.throws(() => applyEdit({ before: base, after: connected }, deleted));
  assert.throws(() => applyEdit({ before: base, after: deleted }, connected));
  assert.throws(() => applyEdit({ before: base, after: moved }, deleted));
  assert.throws(() => applyEdit({ before: base, after: moved }, moved));
  assert.throws(() => applyEdit({ before: base, after: edited }, edited));
  assert.deepEqual(applyEdit({ before: base, after: { ...deleted, edges: [first] } }, base, false), deleted);
  const history = new FlowHistory();
  history.add({ before: deleted, after: base });
  history.peer(connected);
  assert.equal(history.step(connected, false, topology), null);
});

test("a canvas move preserves the file's absent defaults, view fields and extension data", () => {
  const saved = { ...base, nodes: [{ ...base.nodes[0], params: undefined, extra: true }, base.nodes[1]] };
  assert.deepEqual(applyEdit({ before: base, after: moved }, saved, false).nodes[0], {
    ...saved.nodes[0],
    pos: [120, 45],
  });
});
