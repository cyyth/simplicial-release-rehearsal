import { strict as assert } from "node:assert";
import { test } from "node:test";
import {
  applyGraphEdit,
  applyEdit,
  expandGraph,
  ordinaryDocument,
  ordinaryGraph,
  recoveryEdits,
  FlowHistory,
  type LiveDocument,
  flowAdapter,
  topology,
  wireId,
} from "../src/flow/liveGraph.ts";
import { resolveMasks } from "../src/flow/pss.ts";
import { checkSaveBindings, renameBindings } from "../src/flow/variableBindings.ts";
import type { Graph, GraphEdge, GraphGroup, StationFlow } from "../src/protocol.ts";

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

function scoped(name: string): LiveDocument & { flow: Graph & { groups: GraphGroup[] } } {
  return {
    variables: [{ name, type: "number", value: 52 }],
    variableOverrides: { gain: { expr: `${name} * 2` } },
    flow: {
      nodes: [
        { id: "x", type: "constant", params: { x: { var: name }, text: "hold" } },
        { id: "y", type: "constant", params: { x: { expr: "hold + local" }, y: { var: "hold" } } },
        { id: "z", type: "constant", params: { x: { expr: `${name} + threshold + hold_2` } } },
      ],
      edges: [],
      groups: [
        {
          id: "inner",
          kind: "subsystem",
          parent: "frame",
          nodes: ["y"],
          mask: [{ name: "local", type: "number", value: 1 }],
          values: { local: { expr: "hold * 2" } },
        },
        { id: "frame", kind: "visual", parent: "outer", nodes: [] },
        {
          id: "outer",
          kind: "story",
          nodes: [],
          mask: [
            { name: "hold", type: "number", value: 19 },
            { name: "k", type: "number", value: 0 },
          ],
          values: { hold: { var: name }, k: { expr: "hold + 1" } },
        },
        { id: "other", kind: "subsystem", nodes: ["z"] },
        {
          id: "linked",
          kind: "subsystem",
          parent: "other",
          nodes: [],
          source: { path: "part.pss", name: "part", version: "1.0.0" },
          values: { x: { var: name }, y: { expr: `2 * ${name} + ${name}` }, text: "hold" },
        },
      ],
    },
  };
}

test("nested masks shadow globals except in their own instance binding, including formulas and links", () => {
  const before = scoped("hold"),
    after = scoped("changed");
  const rename = { before, after };
  const flow = renameBindings(before.flow, "hold", "changed");
  assert.deepEqual(flow, after.flow);
  assert.deepEqual(resolveMasks(flow).nodes[1].params, {
    x: { expr: "(changed) + ((changed) * 2)" },
    y: { var: "changed" },
  });
  assert.deepEqual(before, scoped("hold"));
  assert.deepEqual(applyEdit(rename, before), after);
  const expanded = structuredClone(before.flow);
  expanded.groups.reverse();
  expanded.groups[0].nodes.push("linked/g");
  expanded.nodes.push({ id: "linked/g", type: "gain", params: { k: { var: "x" } } });
  const painted = expandGraph(before.flow, after.flow, expanded);
  assert.deepEqual(painted.groups?.[0], { ...expanded.groups[0], values: after.flow.groups[4].values });
  assert.deepEqual(painted.nodes.at(-1), expanded.nodes.at(-1));
  assert.deepEqual(expandGraph(after.flow, before.flow, painted), expanded);
});

test("capture, active mask defaults, partial renames and unrelated group edits are refused", () => {
  const before = scoped("hold");
  const adapter = flowAdapter(topology, () => {});
  const invalid = (change: (groups: GraphGroup[], nodes: Graph["nodes"]) => void) => {
    const after = scoped("changed");
    change(after.flow.groups, after.flow.nodes);
    assert.throws(() => adapter.apply(before, { before, after }, "local"));
    assert.throws(() => applyEdit({ before, after }, before, false));
  };
  invalid((g) => Object.assign(g[4].values ?? {}, { y: { expr: "2 * hold + changed" } }));
  invalid((g) => Object.assign(g[4], { source: { path: "other.pss", name: "part" } }));
  invalid((g) => Object.assign(g[2], { mask: [] }));
  invalid((g) => Object.assign(g[0], { parent: "outer" }));
  invalid((g) => Object.assign(g[0], { values: { local: { expr: "changed * 2" } } }));
  invalid((_, n) => Object.assign(n[1].params ?? {}, { y: { var: "changed" } }));
  invalid((g) => Object.assign(g[4].values ?? {}, { x: { var: "other" } }));
  invalid((_, n) => Object.assign(n[2], { params: { x: { expr: "changed + threshold + changed_2" } } }));
  const misuse = scoped("hold");
  misuse.flow.groups[4].values = { x: { var: "other" } };
  assert.throws(() => applyEdit({ before, after: misuse }, before));
  for (const id of [2, 3, 4]) {
    const capture = scoped("hold");
    const g = capture.flow.groups[id];
    g.mask = [...(g.mask ?? []), { name: "changed", type: "number", value: 7 }];
    assert.throws(() => renameBindings(capture.flow, "hold", "changed"), /local parameter/);
  }
  const active = scoped("hold");
  active.flow.groups[3].mask = [{ name: "k", type: "number", expr: "hold * 3" }];
  assert.throws(() => renameBindings(active.flow, "hold", "changed"), /default/);
  assert.throws(() => renameBindings(before.flow, "hold", "threshold"), /already uses/);
});

test("a peer binding invalidates rename history across both undo and redo, but an independent move survives", () => {
  const before = scoped("hold"),
    after = scoped("changed");
  for (const redo of [false, true]) {
    const history = new FlowHistory(topology);
    history.add({ before, after });
    if (redo) assert.deepEqual(history.step(after, false)?.after, before);
    const current = redo ? before : after;
    const peer = structuredClone(current);
    peer.flow.nodes[0].params = { ...peer.flow.nodes[0].params, x: 71 };
    history.peer(peer);
    history.peer(current);
    assert.equal(history.step(current, redo), null);
    assert.throws(() => applyEdit({ before: current, after: redo ? after : before }, peer));
  }
  const moved = move(after, "y", 32);
  const history = new FlowHistory(topology);
  history.add({ before, after });
  history.peer(moved);
  const undone = move(before, "y", 32);
  assert.deepEqual(history.step(moved, false)?.after, undone);
  assert.deepEqual(history.step(undone, true)?.after, moved);
});

test("mask substitution can leave a global dependency through siblings", () => {
  const variable = { name: "hold", type: "number" as const, value: 52 };
  const mask = [variable, { ...variable, name: "localGain" }];
  const group: GraphGroup = {
    id: "g",
    kind: "subsystem",
    nodes: ["y"],
    mask,
    values: { hold: { var: "localGain" }, localGain: { var: "hold" } },
  };
  for (const value of [{ var: "localGain" }, { expr: "localGain + 2" }]) {
    const flow: Graph = { nodes: [{ id: "y", type: "constant", params: { value } }], edges: [], groups: [group] };
    const file: StationFlow = { paperboat: 1, station: { name: "scratchpad" }, flow };
    const before = { flow, variables: [variable] };
    checkSaveBindings({ ...file, ...before });
    assert.throws(() => checkSaveBindings(file), /y.value still uses "hold"/);
    assert.throws(() => renameBindings(flow, "hold", "changed"), /still uses "hold"/);
    for (const variables of [[], [{ ...variable, name: "changed" }]]) {
      const after = { flow, variables };
      assert.throws(() => applyEdit({ before, after }, before), /still uses "hold"/);
      assert.throws(
        () => flowAdapter(topology, () => {}).apply(before, { before, after }, "local"),
        /still uses "hold"/,
      );
    }
    const source = { path: "part.pss", name: "part" };
    const linked: Graph = { nodes: [], edges: [], groups: [{ ...group, nodes: [], mask: undefined, source }] };
    const expanded: Graph = {
      ...flow,
      nodes: [{ ...flow.nodes[0], id: "g/y" }],
      groups: [{ ...group, source, nodes: ["g/y"], values: { hold: 19 } }],
    };
    assert.throws(() => checkSaveBindings({ ...file, flow: linked }, [], expanded), /g\/y.value still uses "hold"/);
    assert.throws(() => renameBindings(linked, "hold", "changed", expanded), /still uses "hold"/);
    const nested = {
      ...flow,
      groups: [
        { ...group, parent: "outer" },
        { id: "outer", kind: "subsystem" as const, nodes: [], mask: [variable] },
      ],
    };
    checkSaveBindings({ ...file, flow: nested });
    assert.deepEqual(renameBindings(nested, "hold", "changed"), nested);
    const sibling = { ...flow, groups: [{ ...group, values: { hold: 19, localGain: { var: "hold" } } }] };
    checkSaveBindings({ ...file, flow: sibling });
    assert.deepEqual(renameBindings(sibling, "hold", "changed"), sibling);
  }
});

test("saving a recovered file checks each binding even without any rename history", () => {
  const file: StationFlow = {
    paperboat: 1,
    station: { name: "scratchpad" },
    flow: { nodes: [], edges: [] },
  };
  const dangling = { var: "hold" };
  const formula = { expr: "sqrt(hold + 1e1) + pi" };
  const group: GraphGroup = {
    id: "g",
    kind: "subsystem",
    nodes: [],
    mask: [{ name: "hold", type: "number", value: 19 }],
  };
  for (const value of [dangling, formula]) {
    const node = { id: "x", type: "constant", params: { value } };
    assert.throws(
      () => checkSaveBindings({ ...file, flow: { nodes: [node], edges: [] } }),
      /x.value still uses "hold"/,
    );
    const instance = (values: GraphGroup["values"]): StationFlow => ({
      ...file,
      flow: { ...file.flow, groups: [{ ...group, values }] },
    });
    // The instance's own hold searches outward. Its siblings can read the local default.
    assert.throws(() => checkSaveBindings(instance({ hold: value })), /g.hold still uses "hold"/);
    checkSaveBindings(instance({ other: value }));
    checkSaveBindings(instance({ hold: value }), [{ name: "hold", type: "number", value: 52 }]);
  }
  assert.throws(
    () => checkSaveBindings({ ...file, variables: [{ name: "twice", type: "number", ...formula }] }),
    /twice still uses "hold"/,
  );
  assert.throws(
    () => checkSaveBindings({ ...file, overrides: { variables: { gain: formula } } }),
    /gain still uses "hold"/,
  );
  assert.throws(
    () => checkSaveBindings({ ...file, overrides: { objects: { motor: { props: { speed: dangling } } } } }),
    /motor.speed still uses "hold"/,
  );
  const local = { name: "hold", type: "number" as const, expr: "hold * 2" };
  const linked = { ...group, source: { name: "part", path: "part.pss" }, mask: undefined, values: { gain: formula } };
  const doc = { ...file, flow: { ...file.flow, groups: [linked] } };
  checkSaveBindings(doc, [], { ...file.flow, groups: [{ ...linked, mask: group.mask }] });
  assert.throws(
    () => checkSaveBindings(doc, [], { ...file.flow, groups: [{ ...linked, mask: [local] }] }),
    /g.hold still uses "hold"/,
  );
  checkSaveBindings({ ...doc, flow: { ...doc.flow, groups: [{ ...linked, values: { hold: 3 } }] } }, [], {
    ...file.flow,
    groups: [{ ...linked, mask: [local] }],
  });
});

test("ordinary Save keeps extensions and blocks a canvas-only reversal of a pending rename", () => {
  const file = (name: string) => {
    const { flow, variables, variableOverrides } = scoped(name);
    return {
      paperboat: 1 as const,
      station: { name: "scratchpad" },
      flow,
      variables,
      overrides: { variables: variableOverrides },
    };
  };
  const before = file("hold"),
    after = file("changed");
  const original = { ...before, extra: { custom: true } };
  assert.deepEqual(ordinaryDocument(original, before, after), { ...after, extra: original.extra });
  const station = ["threshold", "hold_2"].map((name) => ({ name, type: "number" as const, value: 1 }));
  checkSaveBindings(after, station);
  for (const baseline of [before, after]) {
    const stale = ordinaryDocument(baseline, baseline, { ...after, flow: before.flow });
    assert.throws(() => checkSaveBindings(stale, station), /still uses "hold"/);
  }
});

test("only undo restores the original wire, omitted defaults and hidden fields after a deletion", () => {
  const file: StationFlow = { paperboat: 1, station: { name: "scratchpad" }, flow: structuredClone(graph) };
  const view = structuredClone(file);
  delete file.flow.nodes[0].params;
  Object.assign(file.flow.nodes[0], { ext: 611, mirror: false });
  Object.assign(file.flow.edges[0], { tag: "original" });
  const source = { file: file.flow, view: view.flow };
  const deleted = { ...view, flow: { nodes: view.flow.nodes.slice(1), edges: [] } };
  const written = ordinaryDocument(file, view, deleted, source);
  assert.deepEqual(written, deleted);
  assert.deepEqual(ordinaryDocument(written, deleted, view, source), file);
  const newBlock = structuredClone(view.flow.nodes[0]);
  const newWire = { from: first.from, to: first.to };
  const replacement = { ...deleted.flow, nodes: [...deleted.flow.nodes, newBlock], edges: [newWire] };
  assert.deepEqual(ordinaryGraph({ view: deleted.flow, file: written.flow }, replacement), replacement);
});

test("ordinary Save transfers independent changes without normalizing untouched fields", () => {
  const file: StationFlow = {
    paperboat: 1,
    station: { name: "scratchpad" },
    variables: [{ name: "hold", type: "number", value: 52 }],
    flow: structuredClone(graph),
    ui: { lock: { arrange: true } },
    run: { duration: 1 },
    overrides: { variables: { gain: { expr: "hold + 2" } } },
  };
  Object.assign(file.flow, { custom: true });
  Object.assign(file.flow.edges[0], { tag: "wire" });
  Object.assign(file.flow.nodes[0], { ext: { title: "note" }, mirror: false });
  assert.ok(file.overrides);
  Object.assign(file.overrides, { extra: 7 });
  const baseline = structuredClone(file);
  delete baseline.ui;
  baseline.flow.nodes.reverse();
  baseline.flow.nodes[0].params = {};
  baseline.flow.nodes[1].params = { x: 1, y: 1, implicit: 3 };
  function edit(doc: StationFlow) {
    assert.ok(doc.variables && doc.overrides);
    doc.variables[0].name = "changed";
    doc.overrides.variables = { gain: { expr: "changed + 2" } };
    doc.run = { dt: 0.01 };
    doc.board = { columns: 4, instruments: [] };
    const a = doc.flow.nodes.find((n) => n.id === "a");
    assert.ok(a?.params);
    a.params.x = { var: "changed" };
    a.pos = [36, 18];
    delete a.comment;
    delete doc.flow.edges[0].points;
    doc.flow.nodes.push({ id: "c", type: "target" });
    return doc;
  }
  const next = edit(structuredClone(baseline));
  const expected = edit(structuredClone(file));
  const written = ordinaryDocument(file, baseline, next);
  assert.deepEqual(written, expected);
  assert.deepEqual(ordinaryDocument(written, next, next), expected);
  const stale = structuredClone(baseline);
  assert.ok(stale.flow.nodes[1].params);
  stale.flow.nodes[1].params.y = 87;
  assert.throws(() => ordinaryDocument(file, stale, edit(structuredClone(stale))), /disagree/);
});

test("recovery splits a rename from positions only, leaving both edits subject to validation", () => {
  const before = scoped("hold"),
    renamed = scoped("changed"),
    after = move(renamed, "x", 36);
  const edits = recoveryEdits(before, after);
  assert.deepEqual(edits, [
    { before, after: renamed },
    { before: renamed, after },
  ]);
  const adapter = flowAdapter(topology, (e) => assert.fail(String(e)));
  assert.deepEqual(
    edits.reduce((doc, step) => adapter.apply(doc, step, "local"), before as LiveDocument),
    after,
  );
  assert.throws(() => applyEdit({ before, after }, before));
  assert.throws(() => recoveryEdits(before, { ...after, variables: [{ name: "changed", value: 71, type: "number" }] }));
  assert.throws(() => recoveryEdits(before, { ...after, flow: { ...after.flow, groups: before.flow.groups } }));
});

test("Board arrangements merge independent instruments and undo only our own gesture", () => {
  const layout = (x: number, y: number): LiveDocument => ({
    flow: graph,
    board: {
      columns: 6,
      instruments: [
        { block: "a", at: [x, 0] },
        { block: "b", at: [3, y] },
      ],
    },
  });
  const before = layout(0, 0),
    after = layout(1, 0),
    peer = layout(0, 1);
  const merged = applyEdit({ before, after }, peer);
  assert.deepEqual(merged, layout(1, 1));
  const history = new FlowHistory(topology);
  history.add({ before, after });
  history.peer(merged);
  assert.deepEqual(history.step(merged, false)?.after, peer);
  assert.deepEqual(history.step(peer, true)?.after, merged);
  assert.throws(() => applyEdit({ before, after }, layout(2, 0)), /another edit/i);
});
