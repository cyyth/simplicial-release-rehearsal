// Ctrl K's items (src/searchItems.ts): commands, blocks, stations and variables, in that order.
import assert from "node:assert/strict";
import { test } from "node:test";
import type { Command } from "@paperboatlab/ui";
import { addableBlocks, blockItems, searchItems } from "../src/searchItems.ts";
import type { BlockDef } from "../src/protocol.ts";

const def = (type: string, group?: string, more: Partial<BlockDef> = {}): BlockDef => ({
  type,
  label: type,
  kind: "function",
  inputs: [],
  outputs: [],
  params: [],
  ...(group ? { group } : {}),
  ...more,
});
const cmd = (id: string, more: Partial<Command> = {}): Command => ({
  id,
  label: id,
  menu: "file",
  group: "g",
  ...more,
  run: more.run ?? (() => {}),
});

test("the blocks one can add: no station object's, sorted by toolkit", () => {
  const list = addableBlocks([def("b", "zeta"), def("cart", "domain", { linked: true }), def("a", "alpha")]);
  assert.deepEqual(
    list.map((b) => b.type),
    ["a", "b"],
  );
});

test("a block item places its block; a monitor shows as the Board's", () => {
  const placed: string[] = [];
  const [scope, gain] = blockItems([def("scope", "sinks", { kind: "monitor" }), def("gain")], (b) =>
    placed.push(b.type),
  );
  assert.equal(scope.icon, "a-board");
  assert.equal(scope.group, "sinks");
  assert.equal(gain.icon, "a-flow");
  assert.equal(gain.group, "Blocks");
  gain.run?.();
  assert.deepEqual(placed, ["gain"]);
});

test("commands first (quiet ones left out, what can't run last), then blocks, stations and variables", () => {
  const opened: string[] = [];
  let shown = 0;
  const items = searchItems({
    commands: [
      cmd("off", { enabled: false, why: "no" }),
      cmd("quiet", { quiet: true }),
      cmd("view.board"),
      cmd("on", { shortcut: "Ctrl O" }),
    ],
    blocks: blockItems([def("gain", "math")], () => {}),
    stations: [
      { url: "ws://localhost:1", name: "here" },
      { url: "ws://localhost:2", name: "there" },
    ],
    url: "ws://localhost:1",
    openStation: (station) => opened.push(station.url ?? station.path ?? ""),
    variables: [
      { name: "k", value: 2, unit: "m" },
      { name: "f", expr: "k*2" },
    ] as never,
    varValues: {},
    showVariables: () => shown++,
  });
  assert.deepEqual(
    items.map((i) => i.id),
    ["view.board", "on", "off", "b:gain", "s:ws://localhost:1", "s:ws://localhost:2", "v:k", "v:f"],
  );
  const byId = Object.fromEntries(items.map((i) => [i.id, i]));
  assert.equal(byId["view.board"].icon, "go");
  assert.equal(byId.on.shortcut, "Ctrl O");
  assert.equal(byId.off.disabled, true);
  assert.equal(byId["b:gain"].group, "Blocks"); // in the full list, under one group
  assert.equal(byId["s:ws://localhost:1"].disabled, true);
  assert.equal(byId["s:ws://localhost:1"].detail, "ws://localhost:1 · open now");
  byId["s:ws://localhost:2"].run?.();
  assert.deepEqual(opened, ["ws://localhost:2"]);
  assert.equal(byId["v:k"].detail, "2 · m");
  assert.equal(byId["v:f"].detail, "ƒ k*2");
  byId["v:k"].run?.();
  assert.equal(shown, 1);
});

test("Ctrl K exposes a visible, not-yet-running package as a station choice", () => {
  const opened: string[] = [];
  const [item] = searchItems({
    commands: [],
    blocks: [],
    stations: [{ name: "motor", version: "1", path: "stations/motor.pst", sha256: "a".repeat(64) }],
    url: "/h/synthetic/simplicial/ws/station/51301",
    openStation: (station) => opened.push(station.path ?? station.url ?? ""),
    variables: [],
    varValues: {},
    showVariables: () => {},
  });
  assert.equal(item.id, "s:package:stations/motor.pst");
  assert.equal(item.label, "Station: motor 1");
  assert.equal(item.detail, "stations/motor.pst · 1");
  assert.equal(item.disabled, false);
  item.run?.();
  assert.deepEqual(opened, ["stations/motor.pst"]);
});
