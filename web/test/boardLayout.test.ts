// The Board's layout in Simplicial: the grid is the kit's (@paperboatlab/ui/board; its own tests moved there with it,
// julix#224 stage 1), the layout is the flow's (its .psf `board`). Here: a layout saved before the move reads through
// the kit's as it did, and the layout the browser kept per station before it moved into the flow file is read once into
// a flow that has none, then removed.
import assert from "node:assert/strict";
import { beforeEach, test } from "node:test";
import { arrange, layoutOf, moveInstrument, setSettings, spanInstrument } from "@paperboatlab/ui/board";
import {
  dropBrowserLayout,
  openingLayout,
  peekBrowserLayout,
  readLayout,
  type Monitor,
} from "../src/board/boardLayout.ts";
import type { BoardLayout } from "../src/protocol.ts";

// the browser's storage, as the page has it
const store = new Map<string, string>();
Object.assign(globalThis, {
  localStorage: {
    getItem: (k: string) => store.get(k) ?? null,
    setItem: (k: string, v: string) => void store.set(k, String(v)),
    removeItem: (k: string) => void store.delete(k),
  },
});
beforeEach(() => store.clear());

/** web/e2e/board.test.ts's full station: two readouts, a Lamp, a Switch, a Choice, a Graph and a Scope. */
const MONITORS: Record<string, Monitor> = {
  position: { kind: "display", size: "compact", order: 0, x: 400, y: 0 },
  time: { kind: "display", size: "compact", order: 0, x: 400, y: 80 },
  over: { kind: "lamp", size: "compact", order: 0, x: 400, y: 160 },
  enable: { kind: "switch", size: "compact", order: 0, x: 400, y: 240 },
  mode: { kind: "choice", order: 0, x: 400, y: 320 },
  trace: { kind: "graph", resizable: true, x: 600, y: 0 },
  scope: { kind: "scope", size: "large", resizable: true, x: 600, y: 160 },
};
/** A layout as a flow saved before the Board moved into the kit holds it (the e2e's, with a span and an old `scope`). */
const SAVED = {
  columns: 6,
  instruments: [
    { block: "position", at: [0, 1] },
    { block: "time", at: [1, 1] },
    { block: "scope", size: "large", at: [2, 1], scope: { window: 2 } },
    { block: "trace", span: [3, 2], at: [0, 3] },
  ],
  decorations: [
    { kind: "label", text: "Position {position:.2f}", at: [0, 0], span: [2, 1] },
    { kind: "section", text: "Signals", at: [2, 1], span: [2, 2] },
    { kind: "hline", at: [0, 3], span: 6 },
  ],
} as unknown as BoardLayout;

const places = (l: BoardLayout | undefined, columns = 6) =>
  Object.fromEntries(arrange(MONITORS, l, columns).instruments.map((p) => [p.block, [p.col, p.row, p.w, p.h]]));

test("a flow saved before the move opens with its layout: the same places, sizes, spans and settings", () => {
  assert.deepEqual(places(SAVED), {
    position: [0, 1, 1, 1],
    time: [1, 1, 1, 1],
    scope: [2, 1, 2, 2],
    trace: [0, 3, 3, 2],
    // the rest by the automatic order: readouts first, the Flow's left to right, top to bottom
    over: [2, 0, 1, 1],
    enable: [3, 0, 1, 1],
    mode: [4, 0, 2, 1],
  });
  const a = arrange(MONITORS, SAVED, 6);
  assert.deepEqual(a.instruments.find((p) => p.block === "scope")?.settings, { window: 2 }, "the old `scope` table");
  assert.deepEqual(
    a.decorations.map((d) => [d.kind, d.text, d.col, d.row, d.w, d.h]),
    [
      ["label", "Position {position:.2f}", 0, 0, 2, 1],
      ["section", "Signals", 2, 1, 2, 2],
      ["hline", "", 0, 3, 6, 1],
    ],
  );
  // saved again, it reads the same, its settings under their own name
  assert.deepEqual(places(layoutOf(a)), places(SAVED));
  assert.deepEqual(layoutOf(a).instruments?.find((i) => i.block === "scope")?.settings, { window: 2 });
});

test("arranging gives the layout a flow saves: a move, a span, an instrument's settings", () => {
  const a = arrange(MONITORS, SAVED, 6);
  const moved = moveInstrument(a, "time", 5, 0);
  assert.deepEqual(places(moved).time, [5, 0, 1, 1]);
  const spanned = spanInstrument(arrange(MONITORS, moved, 6), "trace", 4, 2);
  assert.deepEqual(places(spanned).trace, [0, 3, 4, 2]);
  const set = setSettings(arrange(MONITORS, spanned, 6), "scope", { mode: "xy" });
  // a round trip through the .psf (JSON) changes nothing
  const reopened = JSON.parse(JSON.stringify(set)) as BoardLayout;
  assert.deepEqual(places(reopened), places(set));
  assert.deepEqual(reopened.instruments?.find((i) => i.block === "scope")?.settings, { mode: "xy" });
});

const MINE = ["position", "time", "scope"]; // the monitors of the flow being opened
const OLD: BoardLayout = { columns: 6, instruments: [{ block: "time", at: [5, 0] }] };
const KEY = "paperboat.board:scratchpad";

test("a flow's own layout is its own: the browser's copy is left for another flow", () => {
  store.set(KEY, JSON.stringify(OLD));
  const mine: BoardLayout = { instruments: [{ block: "time", at: [0, 0] }] };
  assert.deepEqual(openingLayout(mine, "scratchpad", MINE), { layout: mine, fromBrowser: false, unreadable: false });
  assert.ok(store.has(KEY));
});

test("a matching browser copy is taken by a flow that has no layout, and it stays until that flow is saved", () => {
  store.set(KEY, JSON.stringify(OLD));
  assert.deepEqual(openingLayout(undefined, "scratchpad", MINE), { layout: OLD, fromBrowser: true, unreadable: false });
  assert.ok(store.has(KEY), "taken, not removed: another flow opened before the save finds it");
  // opened again (the flow was not saved): the same
  assert.equal(openingLayout(undefined, "scratchpad", MINE).fromBrowser, true);
  // saved: gone, and the next flow has the automatic layout
  dropBrowserLayout("scratchpad");
  assert.equal(store.has(KEY), false);
  assert.deepEqual(openingLayout(undefined, "scratchpad", MINE), {
    layout: undefined,
    fromBrowser: false,
    unreadable: false,
  });
});

test("a browser copy that names none of the flow's monitors is another flow's: ignored, and kept", () => {
  const foreign: BoardLayout = {
    columns: 4,
    instruments: [
      { block: "ghost", at: [0, 0] },
      { block: "far", at: [3, 3] },
    ],
  };
  store.set(KEY, JSON.stringify(foreign));
  assert.deepEqual(openingLayout(undefined, "scratchpad", MINE), {
    layout: undefined,
    fromBrowser: false,
    unreadable: false,
  });
  assert.deepEqual(JSON.parse(store.get(KEY) ?? "null"), foreign);
  // no monitors at all
  assert.equal(openingLayout(undefined, "scratchpad", []).fromBrowser, false);
  // a copy that names no instrument
  store.set(KEY, JSON.stringify({ columns: 6, instruments: [] }));
  assert.equal(openingLayout(undefined, "scratchpad", MINE).fromBrowser, false);
});

test("a taken browser copy keeps only the instruments the flow has, and the rest of the layout", () => {
  const copy: BoardLayout = {
    columns: 4,
    tabs: ["Main", "Tab 2"],
    instruments: [
      { block: "ghost", at: [0, 0] },
      { block: "time", at: [3, 3], tab: "Tab 2" },
    ],
    decorations: [{ kind: "hline", at: [0, 1], span: 4 }],
  };
  store.set(KEY, JSON.stringify(copy));
  assert.deepEqual(openingLayout(undefined, "scratchpad", MINE).layout, {
    ...copy,
    instruments: [{ block: "time", at: [3, 3], tab: "Tab 2" }],
  });
});

test("a read-only example never takes the browser's copy, and leaves it", () => {
  store.set(KEY, JSON.stringify(OLD));
  assert.deepEqual(openingLayout(undefined, "scratchpad", MINE, true), {
    layout: undefined,
    fromBrowser: false,
    unreadable: false,
  });
  assert.ok(store.has(KEY));
  // an example's own layout still opens
  const own: BoardLayout = { instruments: [{ block: "scope", at: [1, 1] }] };
  assert.deepEqual(openingLayout(own, "scratchpad", MINE, true).layout, own);
});

test("another station's copy is its own, and no station reads none", () => {
  store.set("paperboat.board:cart-pole", JSON.stringify(OLD));
  assert.equal(openingLayout(undefined, "scratchpad", MINE).fromBrowser, false);
  assert.ok(store.has("paperboat.board:cart-pole"));
  store.set("paperboat.board:", JSON.stringify(OLD));
  assert.equal(peekBrowserLayout("", MINE), undefined);
  assert.ok(store.has("paperboat.board:"), "without a station nothing is taken");
  dropBrowserLayout("");
  assert.ok(store.has("paperboat.board:"));
});

test("a browser copy that isn't a layout is no one's: removed, and not read", () => {
  for (const bad of ["{bad", '"x"', "[]", '{"instruments":5}', '{"instruments":[{"block":"time","span":[0,-1]}]}']) {
    store.set(KEY, bad);
    assert.equal(openingLayout(undefined, "scratchpad", MINE).fromBrowser, false, bad);
    assert.equal(store.has(KEY), false, bad);
  }
});

test("a malformed `board` key opens the flow with the automatic layout, and says so; it takes no browser copy", () => {
  store.set(KEY, JSON.stringify(OLD));
  const unreadable = { layout: undefined, fromBrowser: false, unreadable: true };
  for (const bad of [
    "x",
    5,
    [],
    { instruments: "nope" },
    { instruments: [null] },
    { instruments: [{ block: 5 }] },
    { instruments: [{ block: "time", size: "huge" }] },
    { instruments: [{ block: "time", span: [0, -1] }] },
    { instruments: [{ block: "time", span: [1.5, 1] }] },
    { instruments: [{ block: "time", at: "0,0" }] },
    { instruments: [{ block: "time", at: [0] }] },
    { instruments: [{ block: "time", settings: [] }] },
    { columns: "6" },
    { tabs: [1] },
    { decorations: [null] },
    { decorations: [{ kind: "blob", at: [0, 0] }] },
    { decorations: [{ kind: "label", at: [0, 0], span: [0, 1] }] },
    { decorations: [{ kind: "label", at: [0] }] },
    { decorations: "x" },
  ])
    assert.deepEqual(openingLayout(bad, "scratchpad", MINE), unreadable, JSON.stringify(bad));
  assert.ok(store.has(KEY), "the copy is left for a flow without a board key");
});

test("a readable `board` key opens as it is, whatever else it holds", () => {
  for (const ok of [
    {},
    { columns: 0 },
    { columns: 6, tabs: ["Main"], instruments: [], decorations: [] },
    { instruments: [{ block: "ghost", at: [-5, 999] }], later: true },
    {
      instruments: [
        { block: "scope", size: "large", span: [3, 2], at: [0, 0], settings: { mode: "xy" }, scope: { window: 2 } },
      ],
    },
    SAVED,
    {
      decorations: [
        { kind: "label", text: "{time:.2f}", at: [0, 0], span: [2, 1], style: "note" },
        { kind: "hline", at: [0, 3], span: 6 },
        { kind: "console", at: [0, 4] },
      ],
    },
  ]) {
    assert.deepEqual(readLayout(ok), ok);
    assert.deepEqual(openingLayout(ok, "scratchpad", MINE), { layout: ok, fromBrowser: false, unreadable: false });
  }
});
