import assert from "node:assert/strict";
import { test } from "node:test";
import { commentedOutIds, iconWireCounts, routeCache, routeCanvasWires, wholePixels } from "../src/flow/flowWires.ts";
import { makeNode, makeWire, type FlowNode } from "../src/flow/flowModel.ts";

const gain = {
  type: "gain",
  label: "Gain",
  kind: "function",
  inputs: [{ id: "in", type: "signal" }],
  outputs: [{ id: "out", type: "signal" }],
  params: [],
} as never;
const wire = (s: string, t: string) =>
  makeWire({ source: s, sourceHandle: "out", target: t, targetHandle: "in" }, "signal");

test("wires are counted per port", () => {
  const nodes = [makeNode(gain, "a", 0, 0), makeNode(gain, "b", 200, 0), makeNode(gain, "c", 200, 200)];
  const { count, missing } = iconWireCounts(nodes, [wire("a", "b"), wire("a", "c")]);
  assert.deepEqual(count.get("a"), { out: 2 });
  assert.deepEqual(count.get("b"), { in: 1 });
  assert.equal(missing.size, 0);
});

test("commented-out blocks, not bypassed ones", () => {
  const nodes: FlowNode[] = [
    { ...makeNode(gain, "a", 0, 0), data: { def: gain, params: {}, commented: true } },
    { ...makeNode(gain, "b", 0, 0), data: { def: gain, params: {}, commented: true, commentMode: "through" } },
    makeNode(gain, "c", 0, 0),
  ];
  assert.deepEqual([...commentedOutIds(nodes)], ["a"]);
});

test("a wire is routed from its source port to its target port", () => {
  // Two measured nodes, as React Flow keeps them: one output on the right of a, one input on the left of b.
  const internal = (id: string, x: number, handles: object) =>
    [
      id,
      {
        id,
        position: { x, y: 0 },
        measured: { width: 100, height: 60 },
        internals: { positionAbsolute: { x, y: 0 }, handleBounds: handles },
      } as never,
    ] as const;
  const lookup = new Map<string, never>([
    internal("a", 0, { source: [{ id: "out", x: 96, y: 26, width: 8, height: 8, position: "right" }], target: [] }),
    internal("b", 300, { source: [], target: [{ id: "in", x: -4, y: 26, width: 8, height: 8, position: "left" }] }),
  ] as never);
  const routes = routeCanvasWires(lookup, [wire("a", "b")]);
  const r = routes.get("a.out-b.in")!;
  assert.deepEqual(r.points[0], [100, 30]);
  assert.deepEqual(r.points[r.points.length - 1], [300, 30]);
  assert.equal(routeCanvasWires(lookup, [wire("a", "gone")]).size, 0); // an end that isn't measured: not routed
});

// Opening a flow of 200 blocks took minutes (#573): every render of the canvas, and every one of the 200 measures of a
// block's ports, worked every route out again. What is counted is the routes worked out, never the time they took.
test("routes are worked out again only when the wires or the geometry changed", () => {
  const lookup = new Map() as never;
  const route = () => new Map();
  const cache = routeCache(route as never);
  // the wires shown are a new array, with new wire objects, on every render
  const wires = () => [wire("a", "b"), wire("b", "c")];
  const first = cache.routes(lookup, wires(), "a@0,0");
  for (let i = 0; i < 50; i++) assert.equal(cache.routes(lookup, wires(), "a@0,0"), first);
  assert.equal(cache.passes, 1);
  cache.routes(lookup, wires(), "a@10,0");
  assert.equal(cache.passes, 2, "a part moved");
  cache.routes(lookup, [wire("a", "b")], "a@10,0");
  assert.equal(cache.passes, 3, "a wire gone");
  const bent = [{ ...wire("a", "b"), data: { type: "signal", points: [{ x: 5, y: 5 }] } }];
  cache.routes(lookup, bent as never, "a@10,0");
  assert.equal(cache.passes, 4, "a wire bent");
});

test("the measures of a big flow's blocks, one in each, are one pass of the routes", () => {
  let clock = 0;
  const waiting: (() => void)[] = [];
  const cache = routeCache(
    (() => {
      clock += 100; // a pass that takes long
      return new Map();
    }) as never,
    (again) => waiting.push(again),
    () => clock,
  );
  const lookup = new Map() as never;
  const wires = [wire("a", "b")];
  let asked = 0;
  const first = cache.routes(lookup, wires, "0", () => asked++);
  assert.equal(cache.passes, 1, "the first goes at once");
  for (let i = 1; i <= 200; i++)
    assert.equal(
      cache.routes(lookup, wires, String(i), () => asked++),
      first,
    );
  assert.equal(cache.passes, 1, "200 changes in one task: no pass");
  assert.equal(waiting.length, 1, "asked to look again once");
  waiting[0]();
  assert.equal(asked, 1);
  assert.notEqual(
    cache.routes(lookup, wires, "200", () => asked++),
    first,
  );
  assert.equal(cache.passes, 2, "the changes of the task are one pass");
  assert.equal(cache.routes(lookup, wires, "200"), cache.routes(lookup, wires, "200"));
  assert.equal(cache.passes, 2);
});

test("a flow of many wires waits for the end of the task from its second pass", () => {
  const waiting: (() => void)[] = [];
  const cache = routeCache(
    (() => new Map()) as never,
    (again) => waiting.push(again),
    () => 0,
  );
  const many = Array.from({ length: 80 }, (_, i) => wire(`a${i}`, `b${i}`));
  cache.routes(new Map() as never, many, "0");
  for (let i = 1; i <= 30; i++) cache.routes(new Map() as never, many, String(i));
  assert.equal(cache.passes, 1);
  assert.equal(waiting.length, 1);
  // and a small one, however many changes, goes at once: a dragged block's wires follow it
  const small = routeCache(
    (() => new Map()) as never,
    (again) => waiting.push(again),
    () => 0,
  );
  for (let i = 0; i < 30; i++) small.routes(new Map() as never, [wire("a", "b")], String(i));
  assert.equal(small.passes, 30);
});

test("a port measured again, a hair off, is not a change of the geometry", () => {
  const a = "g0@220,0,64,78[yright@58.99988806406466,23.999969122805098 uleft@-3.000027931084054,23.999969122805098]";
  const b = "g0@220,0,64,78[yright@59.00003746884686,24.000028674303113 uleft@-3.0000131713631983,24.000028674303113]";
  assert.notEqual(a, b);
  assert.equal(wholePixels(a), wholePixels(b));
  assert.equal(wholePixels(a), "g0@220,0,64,78[yright@59,24 uleft@-3,24]");
  assert.notEqual(wholePixels("g0@220,0,64,78[yright@59.6,24]"), wholePixels(b), "a port a pixel off is");
});
