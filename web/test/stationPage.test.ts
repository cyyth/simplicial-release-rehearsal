// The station page's rules (stationPage.ts): which flows are on a station and in what order, the open flow first, and
// what a station provides.
import assert from "node:assert/strict";
import { test } from "node:test";
import { toEntries, type Row } from "../src/hubs.ts";
import type { BlockDef } from "../src/protocol.ts";
import { flowsOnPackage, flowsOnScratchpad, newestFirst, openFirst, providesOf } from "../src/stationPage.ts";

const MOTOR = "stations/MotorMSD.pst";
const rows = toEntries([
  { path: "flows", kind: "folder" },
  { path: "flows/load-disturbance.psf", kind: "file", parent: MOTOR, station: { name: "MotorMSD" }, mtime: 300 },
  { path: "flows/speed-loop.psf", kind: "file", parent: MOTOR, station: { name: "MotorMSD" }, mtime: 900 },
  { path: "flows/step-response.psf", kind: "file", parent: MOTOR, station: { name: "MotorMSD" }, mtime: 500 },
  {
    path: "flows/swing-up.psf",
    kind: "file",
    parent: "stations/Pendulum.pst",
    station: { name: "Pendulum" },
    mtime: 800,
  },
  {
    path: "flows/lost.psf",
    kind: "file",
    parent: null,
    station: { name: "Gearbox" },
    warn: "Gearbox not found",
    mtime: 700,
  },
  { path: "flows/sketch.psf", kind: "file", station: { name: "scratchpad" }, mtime: 100 },
  { path: "flows/older-sketch.psf", kind: "file", station: { name: "scratchpad" }, mtime: 50 },
  { path: "flows/shared-sketch.psf", kind: "file", station: { name: "" }, mtime: 60 },
  {
    path: "stations/MotorMSD.pst",
    kind: "file",
    station: { name: "MotorMSD", version: "0.3.1", sha256: "a" },
    mtime: 10,
  },
] satisfies Row[]);

test("a package's flows are the ones whose reference resolves to it, newest first", () => {
  assert.deepEqual(
    flowsOnPackage(rows, MOTOR).map((f) => [f.name, f.at]),
    [
      ["speed-loop", 900],
      ["step-response", 500],
      ["load-disturbance", 300],
    ],
  );
  assert.deepEqual(flowsOnPackage(rows, "stations/Nothing.pst"), []);
});

test("a flow found nowhere is on no package, and a package is no flow", () => {
  const names = flowsOnPackage(rows, MOTOR).map((f) => f.path);
  assert.ok(!names.includes("flows/lost.psf"));
  assert.ok(!names.includes(MOTOR));
});

test("the scratchpad's flows are the ones whose header names it; a shared hub's nameless ones too", () => {
  assert.deepEqual(
    flowsOnScratchpad(rows, false).map((f) => f.name),
    ["sketch", "older-sketch"],
  );
  assert.deepEqual(
    flowsOnScratchpad(rows, true).map((f) => f.name),
    ["sketch", "shared-sketch", "older-sketch"],
  );
});

test("newest first: a flow with no time comes after those with one, and the same second keeps one order", () => {
  const flows = [
    { path: "b.psf", name: "b" },
    { path: "z.psf", name: "z", at: 5 },
    { path: "a.psf", name: "a", at: 5 },
    { path: "c.psf", name: "c" },
    { path: "new.psf", name: "new", at: 9 },
  ];
  assert.deepEqual(
    newestFirst(flows).map((f) => f.name),
    ["new", "a", "z", "b", "c"],
  );
  assert.deepEqual(
    flows.map((f) => f.name),
    ["b", "z", "a", "c", "new"],
    "the list given is not reordered",
  );
});

test("the flow open is first and marked; one that is not listed changes nothing", () => {
  const flows = flowsOnPackage(rows, MOTOR);
  const shown = openFirst(flows, "flows/step-response.psf");
  assert.deepEqual(
    shown.map((f) => [f.name, !!f.open]),
    [
      ["step-response", true],
      ["speed-loop", false],
      ["load-disturbance", false],
    ],
  );
  assert.deepEqual(openFirst(flows, "flows/other.psf"), flows);
  assert.deepEqual(openFirst(flows, undefined), flows);
});

const block = (type: string, group: string | undefined, more: Partial<BlockDef> = {}): BlockDef => ({
  type,
  label: type,
  kind: "function",
  inputs: [],
  outputs: [],
  params: [],
  ...(group ? { group } : {}),
  ...more,
});

test("the scratchpad provides its toolkits, once each, in the order they come", () => {
  const blocks = [block("sine", "signal"), block("const", "base"), block("sum", "signal"), block("qp", "optimization")];
  assert.deepEqual(providesOf(blocks, "scratchpad", true), [
    { label: "Toolkits", items: ["signal", "base", "optimization"], more: 0 },
  ]);
  assert.deepEqual(providesOf([], "scratchpad", true), []);
});

test("the scratchpad's toolkits leave out group, the In and Out blocks every catalog has", () => {
  const blocks = [block("sine", "signal"), block("inport", "group"), block("const", "base"), block("outport", "group")];
  assert.deepEqual(providesOf(blocks, "scratchpad", true), [{ label: "Toolkits", items: ["signal", "base"], more: 0 }]);
  assert.deepEqual(providesOf([block("inport", "group")], "scratchpad", true), [], "nothing left: no empty list");
});

test("another station provides its own blocks and the signals its probes read", () => {
  const blocks = [
    block("motor-msd", "motor-msd", {
      linked: true,
      kind: "source",
      outputs: [
        { id: "x", type: "signal" },
        { id: "v", type: "signal" },
      ],
    }),
    block("torque", "motor-msd", { kind: "source", outputs: [{ id: "y", type: "signal" }] }),
    block("speed", "motor-msd", {
      kind: "probe",
      outputs: [
        { id: "v", type: "signal" },
        { id: "omega", type: "signal" },
      ],
    }),
    block("sine", "signal", { outputs: [{ id: "y", type: "signal" }] }),
    block("filter", "opencv", { kind: "probe", outputs: [{ id: "image", type: "image" }] }),
  ];
  assert.deepEqual(providesOf(blocks, "motor-msd", false), [
    { label: "Blocks", items: ["motor-msd", "torque", "speed"], more: 0 },
    { label: "Signals", items: ["x", "v", "omega"], more: 0 },
  ]);
});

test("a long list shows its first names and says how many more there are", () => {
  const many = Array.from({ length: 30 }, (_, i) => block(`b${i}`, "mine"));
  const [blocks] = providesOf(many, "mine", false);
  assert.equal(blocks?.items.length, 24);
  assert.equal(blocks?.more, 6);
  assert.deepEqual(providesOf([block("sine", "signal")], "mine", false), []);
});
