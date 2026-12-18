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

function move(g: Graph, id: string, x: number): Graph {
  return { ...g, nodes: g.nodes.map((n) => (n.id === id ? { ...n, pos: [x, 0] } : n)) };
}

test("a peer moving a new block back to its first position owns it across the whole undo stack", () => {
  const history = new FlowHistory();
  const added = move({ ...base, edges: [] }, "a", 10);
  const local = move(added, "a", 20);
  history.add({ before: deleted, after: added });
  history.add({ before: added, after: local });
  history.peer(added);
  assert.equal(history.step(added, false, topology), null);
});

test("a peer returning to an intermediate position invalidates older moves but keeps independent inverses", () => {
  const history = new FlowHistory();
  const other = move(base, "b", 30);
  const ten = move(other, "a", 10);
  const param = move(move(edited, "b", 30), "a", 10);
  const twenty = move(param, "a", 20);
  history.add({ before: base, after: other });
  history.add({ before: other, after: ten });
  history.add({ before: ten, after: param });
  history.add({ before: param, after: twenty });
  history.peer(param);
  assert.deepEqual(history.step(param, false, topology)?.after, ten);
  const onlyPeer = move(base, "a", 10);
  assert.deepEqual(history.step(ten, false, topology)?.after, onlyPeer);
  assert.equal(history.step(onlyPeer, false, topology), null);
  assert.deepEqual(history.step(onlyPeer, true, topology)?.after, ten);
  assert.deepEqual(history.step(ten, true, topology)?.after, param);
  assert.equal(history.step(param, true, topology), null);
});

test("redo skips every move on a peer-owned field while retaining an independent change", () => {
  const history = new FlowHistory();
  const ten = move(base, "a", 10);
  const twenty = move(base, "a", 20);
  const both = move(twenty, "b", 40);
  history.add({ before: base, after: ten });
  history.add({ before: ten, after: twenty });
  history.add({ before: twenty, after: both });
  assert.deepEqual(history.step(both, false, topology)?.after, twenty);
  assert.deepEqual(history.step(twenty, false, topology)?.after, ten);
  assert.deepEqual(history.step(ten, false, topology)?.after, base);
  history.peer(ten);
  const independent = move(ten, "b", 40);
  assert.deepEqual(history.step(ten, true, topology)?.after, independent);
  assert.equal(history.step(independent, true, topology), null);
});

test("a peer changing a value and restoring it cannot revive either stack or claim another parameter", () => {
  const history = new FlowHistory();
  const y = { ...base, nodes: [{ ...base.nodes[0], params: { x: 1, y: 7 } }, base.nodes[1]] };
  const x = { ...y, nodes: [{ ...y.nodes[0], params: { x: 2, y: 7 } }, y.nodes[1]] };
  const later = { ...y, nodes: [{ ...y.nodes[0], params: { x: 3, y: 7 } }, y.nodes[1]] };
  history.add({ before: base, after: y });
  history.add({ before: y, after: x });
  history.add({ before: x, after: later });
  assert.deepEqual(history.step(later, false, topology)?.after, x);
  history.peer(y);
  history.peer(x);
  assert.equal(history.step(x, true, topology), null);
  assert.deepEqual(history.step(x, false, topology)?.after, edited);
  assert.equal(history.step(edited, false, topology), null);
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
