// The Board's layout in Simplicial: the grid is the kit's (@paperboatlab/ui/board; its own tests moved there with it,
// julix#224 stage 1), the layout is the flow's (its .psf `board`). Here: a layout saved before the move reads through
// the kit's as it did, and the layout the browser kept per station before it moved into the flow file is read once into
// a flow that has none, then removed.
import assert from "node:assert/strict";
import { beforeEach, test } from "node:test";
import { arrange, layoutOf, moveInstrument, setSettings, spanInstrument } from "@paperboatlab/ui/board";
import { openingLayout, takeBrowserLayout, type Monitor } from "../src/board/boardLayout.ts";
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

test("the browser's old copy is read once into a flow that has none, then removed", () => {
  const old: BoardLayout = { columns: 6, instruments: [{ block: "time", at: [5, 0] }] };
  store.set("paperboat.board:scratchpad", JSON.stringify(old));
  store.set("paperboat.board:cart-pole", JSON.stringify(old));
  // a flow with its own layout keeps it, and leaves the browser's for a flow that has none
  const mine: BoardLayout = { instruments: [{ block: "time", at: [0, 0] }] };
  assert.deepEqual(openingLayout(mine, "scratchpad"), { layout: mine, fromBrowser: false });
  assert.ok(store.has("paperboat.board:scratchpad"));
  // a flow with none takes it (a change to save), and it is gone from the browser
  assert.deepEqual(openingLayout(undefined, "scratchpad"), { layout: old, fromBrowser: true });
  assert.equal(store.has("paperboat.board:scratchpad"), false);
  // once: the next flow with none has the station's
  assert.deepEqual(openingLayout(undefined, "scratchpad"), { layout: undefined, fromBrowser: false });
  // another station's copy is its own
  assert.deepEqual(store.has("paperboat.board:cart-pole"), true);
});

test("a browser copy that isn't a layout is removed and not read; no station reads none", () => {
  store.set("paperboat.board:scratchpad", JSON.stringify({ columns: 6 }));
  assert.equal(takeBrowserLayout("scratchpad"), undefined);
  assert.equal(store.has("paperboat.board:scratchpad"), false);
  store.set("paperboat.board:", JSON.stringify({ instruments: [] }));
  assert.equal(takeBrowserLayout(""), undefined);
  assert.ok(store.has("paperboat.board:"), "without a station nothing is taken");
});
