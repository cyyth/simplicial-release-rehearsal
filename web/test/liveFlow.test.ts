import { strict as assert } from "node:assert";
import { test } from "node:test";
import {
  applyGraphEdit,
  applyEdit,
  FlowHistory,
  type LiveDocument,
  flowAdapter,
  topology,
  wireId,
} from "../src/flow/liveGraph.ts";
import type { Graph, GraphEdge } from "../src/protocol.ts";

const first: GraphEdge = { from: ["a", "y"], to: ["b", "u"], points: [[5, 15]] };
const graph: Graph = {
  nodes: [
    { id: "a", type: "source", pos: [0, 0], params: { x: 1, y: 1 }, comment: "note", rotation: 90 },
    { id: "b", type: "target", pos: [200, 30] },
  ],
  edges: [first],
};
const base = { flow: graph };
const moved: LiveDocument = { flow: { ...graph, nodes: [{ ...graph.nodes[0], pos: [120, 45] }, graph.nodes[1]] } };
const edited = { flow: { ...graph, nodes: [{ ...graph.nodes[0], params: { x: 2, y: 1 } }, graph.nodes[1]] } };
const deleted = { flow: { nodes: [graph.nodes[1]], edges: [] } };

test("rebase a move and a parameter change in either order and undo only this window", () => {
  const adapter = flowAdapter(topology, (e) => assert.fail(String(e)));
  const local = { before: base, after: moved };
  const peer = { before: base, after: edited };
  const [ours, theirs] = adapter.rebase(local, peer);
  const current = adapter.apply(moved, theirs, "peer");
  assert.deepEqual(current, adapter.apply(edited, ours, "local"));
  assert.deepEqual(current.flow.nodes[0], { ...edited.flow.nodes[0], pos: [120, 45] });
  const history = new FlowHistory(topology);
  history.add(local);
  history.peer(current);
  assert.deepEqual(history.step(current, false)?.after, edited);
  assert.deepEqual(history.step(edited, true)?.after, current);
  history.peer(edited);
  history.peer(current);
  assert.equal(history.step(current, false), null);
});

function move(g: LiveDocument, id: string, x: number): LiveDocument {
  return { ...g, flow: { ...g.flow, nodes: g.flow.nodes.map((n) => (n.id === id ? { ...n, pos: [x, 0] } : n)) } };
}

test("a peer moving a new block back to its first position owns it across the whole undo stack", () => {
  const history = new FlowHistory(topology);
  const added = move({ flow: { ...graph, edges: [] } }, "a", 10);
  const local = move(added, "a", 20);
  history.add({ before: deleted, after: added });
  history.add({ before: added, after: local });
  history.peer(added);
  assert.equal(history.step(added, false), null);
});

test("a peer returning to an intermediate position invalidates older moves but keeps independent inverses", () => {
  const history = new FlowHistory(topology);
  const other = move(base, "b", 30);
  const ten = move(other, "a", 10);
  const param = move(move(edited, "b", 30), "a", 10);
  const twenty = move(param, "a", 20);
  history.add({ before: base, after: other });
  history.add({ before: other, after: ten });
  history.add({ before: ten, after: param });
  history.add({ before: param, after: twenty });
  history.peer(param);
  assert.deepEqual(history.step(param, false)?.after, ten);
  const onlyPeer = move(base, "a", 10);
  assert.deepEqual(history.step(ten, false)?.after, onlyPeer);
  assert.equal(history.step(onlyPeer, false), null);
  assert.deepEqual(history.step(onlyPeer, true)?.after, ten);
  assert.deepEqual(history.step(ten, true)?.after, param);
  assert.equal(history.step(param, true), null);
});

test("redo skips every move on a peer-owned field while retaining an independent change", () => {
  const history = new FlowHistory(topology);
  const ten = move(base, "a", 10);
  const twenty = move(base, "a", 20);
  const both = move(twenty, "b", 40);
  history.add({ before: base, after: ten });
  history.add({ before: ten, after: twenty });
  history.add({ before: twenty, after: both });
  assert.deepEqual(history.step(both, false)?.after, twenty);
  assert.deepEqual(history.step(twenty, false)?.after, ten);
  assert.deepEqual(history.step(ten, false)?.after, base);
  history.peer(ten);
  const independent = move(ten, "b", 40);
  assert.deepEqual(history.step(ten, true)?.after, independent);
  assert.equal(history.step(independent, true), null);
});

test("a peer changing a value and restoring it cannot revive either stack or claim another parameter", () => {
  const history = new FlowHistory(topology);
  const param = (x: number) => ({
    flow: { ...graph, nodes: [{ ...graph.nodes[0], params: { x, y: 7 } }, graph.nodes[1]] },
  });
  const y = param(1),
    x = param(2),
    later = param(3);
  history.add({ before: base, after: y });
  history.add({ before: y, after: x });
  history.add({ before: x, after: later });
  assert.deepEqual(history.step(later, false)?.after, x);
  history.peer(y);
  history.peer(x);
  assert.equal(history.step(x, true), null);
  assert.deepEqual(history.step(x, false)?.after, edited);
  assert.equal(history.step(edited, false), null);
});

test("parameter identity and wire identity include both ports, bends and linked subsystems survive", () => {
  const linked: Graph = {
    ...graph,
    nodes: [{ ...graph.nodes[0], params: { x: 1, y: 8 } }, graph.nodes[1]],
    edges: [...graph.edges, { from: ["a", "z"], to: ["b", "v"] }, { from: ["link/inner", "y"], to: ["b", "w"] }],
    groups: [{ id: "link", kind: "subsystem", source: { path: "control.pss", name: "control" }, nodes: [] }],
  };
  const next = applyGraphEdit({ before: graph, after: edited.flow }, linked);
  assert.deepEqual(next.nodes[0].params, { x: 2, y: 8 });
  assert.deepEqual(next.groups, linked.groups);
  assert.deepEqual(next.edges, linked.edges);
  assert.notEqual(wireId(next.edges[0]), wireId(next.edges[1]));
  const disconnected = applyGraphEdit({ before: graph, after: { ...graph, edges: [] } }, linked);
  assert.deepEqual(disconnected.edges, linked.edges.slice(1));
});

test("stale deletes, conflicting moves and connecting to a deleted block fail atomically", () => {
  const wire: GraphEdge = { from: ["a", "y"], to: ["b", "other"] };
  const connected = { ...graph, edges: [first, wire] };
  assert.throws(() => applyGraphEdit({ before: graph, after: connected }, deleted.flow));
  assert.throws(() => applyGraphEdit({ before: graph, after: deleted.flow }, connected));
  assert.throws(() => applyGraphEdit({ before: graph, after: moved.flow }, deleted.flow));
  assert.throws(() => applyGraphEdit({ before: graph, after: moved.flow }, moved.flow));
  assert.throws(() => applyGraphEdit({ before: graph, after: edited.flow }, edited.flow));
  assert.deepEqual(
    applyGraphEdit({ before: graph, after: { ...deleted.flow, edges: [first] } }, graph, false),
    deleted.flow,
  );
  const history = new FlowHistory(topology);
  history.add({ before: deleted, after: base });
  history.peer({ flow: connected });
  assert.equal(history.step({ flow: connected }, false), null);
});

test("a canvas move preserves the file's absent defaults, view fields and extension data", () => {
  const saved = { ...graph, nodes: [{ ...graph.nodes[0], params: undefined, extra: true }, graph.nodes[1]] };
  assert.deepEqual(applyGraphEdit({ before: graph, after: moved.flow }, saved, false).nodes[0], {
    ...saved.nodes[0],
    pos: [120, 45],
  });
});

test("a peer using a port retires reconnect on undo and redo, even after freeing the port", () => {
  const alternate: GraphEdge = { from: ["a", "other"], to: first.to };
  const disconnected = { flow: { ...graph, edges: [] } };
  const occupied = { flow: { ...graph, edges: [alternate] } };
  const check = (g: Graph) => {
    topology(g);
    if (g.edges.length > 1) throw new Error("occupied");
  };
  for (const redo of [false, true]) {
    const history = new FlowHistory(check);
    if (redo) {
      history.add({ before: disconnected, after: base });
      assert.deepEqual(history.step(base, false)?.after, disconnected);
    } else history.add({ before: base, after: disconnected });
    history.peer(occupied);
    history.peer(disconnected);
    assert.equal(history.step(disconnected, redo), null);
  }
  // Also guard the final invocation in case the rules changed in place.
  const history = new FlowHistory(check);
  history.add({ before: base, after: disconnected });
  assert.equal(history.step(occupied, false), null);
});

test("a rename merges with a move, but cannot leave a peer binding or formula dangling", () => {
  function bound(name: string): LiveDocument {
    return {
      variables: [
        { name, type: "number", value: 52 },
        { name: "twice", type: "number", expr: `${name} * 2` },
      ],
      variableOverrides: { gain: { expr: `${name} / 2` } },
      flow: { ...graph, nodes: [{ ...graph.nodes[0], params: { x: { var: name } } }, graph.nodes[1]] },
    };
  }
  const before = bound("hold"),
    after = bound("changed");
  const rename = { before, after };
  const peer = move(before, "b", 50);
  const merged = move(after, "b", 50);
  assert.deepEqual(applyEdit(rename, peer), merged);
  assert.deepEqual(applyEdit({ before, after: peer }, after), merged);
  assert.throws(() => applyEdit(rename, bound("other")));
  const history = new FlowHistory(topology);
  history.add(rename);
  history.peer(merged);
  assert.deepEqual(history.step(merged, false)?.after, peer);
  assert.deepEqual(history.step(peer, true)?.after, merged);
  for (const value of [{ var: "hold" }, { expr: "hold * 3" }]) {
    const newUse = {
      ...before,
      flow: { ...graph, nodes: [before.flow.nodes[0], { ...graph.nodes[1], params: { value } }] },
    };
    assert.throws(() => applyEdit(rename, newUse));
    assert.throws(() => applyEdit({ before, after: newUse }, after));
  }
  const peerUse = {
    ...after,
    flow: { ...graph, nodes: [after.flow.nodes[0], { ...graph.nodes[1], params: { x: { var: "changed" } } }] },
  };
  history.peer(peerUse);
  assert.equal(history.step(peerUse, false), null);
});
