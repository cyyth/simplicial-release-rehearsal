// End to end: the Board as it is before it moves onto the kit's (the figure Board's build plan, julix#224, stage 1).
// The owner (2026-12-14): moving the Board into the kit must leave Simplicial's Board looking and working the same,
// so stage 2 (Simplicial on @paperboatlab/ui/board) must pass this test and match the screenshots in
// web/e2e/board-shots/, apart from the changes it means to make, which it lists. A full station's Board (the scratchpad
// with every kind of instrument it has but the 3D view and the speaker, and a layout with a section, a label with a
// live value and a rule): arranging (a drag to a cell, the arrow keys), resizing a plot by its corner, the sizes, the
// remove key on a decoration (and Delete), tabs (a new one, an instrument moved to it, the strip), the empty state, and
// the instruments following a run. SIMPLICIAL_BOARD_SHOTS=<dir> saves the screenshots (light and dark, 1440 and 560 px).
// Where the Board's markup is named is in SEL, so a Board drawn by the kit changes only that.
import assert from "node:assert/strict";
import fs from "node:fs";
import path from "node:path";
import { test } from "node:test";
import { missing, type Page, sleep, startApp, tempDir, testEnv } from "./harness.ts";

const SEL = {
  board: ".pg-board .board",
  grid: ".pg-board .board-grid",
  card: ".pg-board .board-grid > .board-cell",
  slot: ".pg-board .board-grid > .board-slot",
  deco: ".pg-board .board-grid > .board-deco",
  empty: ".pg-board .board-empty",
  sizes: ".board-cell-tools .seg",
  corner: ".board-cell-grip",
  remove: ".board-deco-tools .remove",
  arrangeBar: ".pg-board .board-arrange",
  tabs: '.pg-board [role="tablist"][aria-label="Board tabs"]',
  tabDrop: ".pg-board .board-arrange .board-tab-drop",
  name: "figcaption b",
};
const CTRL = 2;
const WIDE = 1440,
  NARROW = 560;

/** A Board with every instrument kind the scratchpad offers but the 3D view and the speaker (seven), wired to a sine and a ramp. */
const FULL = {
  paperboat: 1,
  station: { name: "scratchpad" },
  flow: {
    nodes: [
      { id: "wave", type: "sine", pos: [0, 0] },
      { id: "ramp", type: "ramp", pos: [0, 160] },
      { id: "high", type: "compare", pos: [200, 160] },
      { id: "position", type: "display", pos: [400, 0] },
      { id: "time", type: "display", pos: [400, 80] },
      { id: "over", type: "lamp", pos: [400, 160] },
      { id: "enable", type: "switch", pos: [400, 240] },
      { id: "mode", type: "choice", pos: [400, 320] },
      { id: "trace", type: "graph", pos: [600, 0] },
      { id: "scope", type: "scope", pos: [600, 160] },
    ],
    edges: [
      { from: ["wave", "y"], to: ["position", "in"] },
      { from: ["ramp", "y"], to: ["time", "in"] },
      { from: ["ramp", "y"], to: ["high", "a"] },
      { from: ["high", "y"], to: ["over", "in"] },
      { from: ["wave", "y"], to: ["trace", "in"] },
      { from: ["wave", "y"], to: ["scope", "a"] },
      { from: ["ramp", "y"], to: ["scope", "b"] },
    ],
  },
  board: {
    columns: 6,
    instruments: [
      { block: "position", at: [0, 1] },
      { block: "time", at: [1, 1] },
      { block: "scope", size: "large", at: [2, 1] },
    ],
    decorations: [
      { kind: "label", text: "Position {position:.2f}", at: [0, 0], span: [2, 1] },
      { kind: "section", text: "Signals", at: [2, 1], span: [2, 2] },
      { kind: "hline", at: [0, 3], span: 6 },
    ],
  },
  run: { duration: 30 },
};

type Cell = { col: number; row: number; w: number; h: number };
/** Where a grid item sits, in cells (its grid area, as laid out). */
const AREA = (el: string) => `(() => { const s = getComputedStyle(${el});
  const span = (end, start) => /span (\\d+)/.test(end) ? +end.match(/span (\\d+)/)[1] : +end - +start;
  return { col: +s.gridColumnStart - 1, row: +s.gridRowStart - 1, w: span(s.gridColumnEnd, s.gridColumnStart), h: span(s.gridRowEnd, s.gridRowStart) }; })()`;
const card = (name: string) =>
  `[...document.querySelectorAll(${JSON.stringify(SEL.card)})].find((c) => c.querySelector(${JSON.stringify(SEL.name)})?.textContent.trim() === ${JSON.stringify(name)})`;
const slot = (col: number, row: number) =>
  `[...document.querySelectorAll(${JSON.stringify(SEL.slot)})].find((s) => { const g = getComputedStyle(s); return +g.gridColumnStart === ${col + 1} && +g.gridRowStart === ${row + 1}; })`;

/** The flow `doc` on the scratchpad, its Board shown (Alt 3); `body` drives it. */
async function onBoard(
  name: string,
  doc: object,
  body: (page: Page, shot: (n: string) => Promise<void>) => Promise<void>,
) {
  const tmp = tempDir(name);
  const folder = path.join(tmp, "flows"),
    home = path.join(tmp, "home");
  fs.mkdirSync(folder);
  fs.mkdirSync(home);
  fs.writeFileSync(path.join(folder, "board.psf"), JSON.stringify(doc));
  fs.writeFileSync(path.join(home, "settings.json"), JSON.stringify({ version: 1, theme: "light", scale: 1 }));
  const app = await startApp(tmp, { folder, env: testEnv(tmp, { HOME: home }) });
  const { page } = app;
  try {
    await page.cmd("Page.navigate", { url: app.url("board.psf") });
    await page.until("the flow", `document.querySelector(".pg-flow .sum")?.textContent.startsWith("board.psf")`, 40000);
    await page.key("3", "Digit3", 51, 1); // Alt 3: the Board
    await page.until("the Board in view", `!document.querySelector(".pg-board").inert`);
    await page.settled();
    const shot = async (n: string) => {
      const dir = process.env.SIMPLICIAL_BOARD_SHOTS;
      if (!dir) return;
      fs.mkdirSync(dir, { recursive: true });
      await page.run(`document.querySelectorAll(".toast").forEach((t) => t.remove())`);
      await page.settled();
      const r = (await page.cmd("Page.captureScreenshot", { format: "png" })) as { result?: { data?: string } };
      fs.writeFileSync(path.join(dir, `board-${n}.png`), Buffer.from(r.result!.data!, "base64"));
    };
    await body(page, shot);
    assert.deepEqual(page.errors, []);
  } finally {
    await app.stop();
  }
}

const arrangeKey = `[...document.querySelectorAll(".pg-board .panel-head .key, .pg-board .panel-tools .key")].find((k) => /^(Arrange|Done)$/.test(k.textContent.trim()))`;
async function arrange(page: Page, on: boolean) {
  if ((await page.run<string>(`${arrangeKey}?.getAttribute("aria-pressed")`)) !== String(on))
    await page.mouse(arrangeKey);
  await page.until(
    `Arrange ${on ? "on" : "off"}`,
    `${on ? "" : "!"}document.querySelector(${JSON.stringify(SEL.arrangeBar)})`,
  );
  await page.settled();
}
const area = (page: Page, name: string) => page.run<Cell>(AREA(card(name)));

/** A drag of `what` (an instrument or decoration) to the cell (col, row), as the browser's drag and drop sends it:
 *  dragstart where it is grabbed (its top-left cell), dragover and drop on the cell, dragend. */
async function dragTo(page: Page, what: string, col: number, row: number) {
  await page.run(`(async () => {
    const el = ${what}, to = ${slot(col, row)}, grid = document.querySelector(${JSON.stringify(SEL.grid)});
    if (!el || !to) throw new Error("no instrument or no cell to drag to");
    const a = el.getBoundingClientRect(), b = to.getBoundingClientRect(), dt = new DataTransfer();
    const at = (r) => ({ clientX: r.left + 10, clientY: r.top + 10 });
    const fire = (t, type, p) => t.dispatchEvent(new DragEvent(type, { bubbles: true, cancelable: true, dataTransfer: dt, ...p }));
    const frame = () => new Promise((r) => requestAnimationFrame(() => r()));
    fire(el, "dragstart", at(a)); await frame();
    fire(grid, "dragover", at(b)); await frame();
    fire(grid, "drop", at(b)); fire(el, "dragend", at(b)); await frame();
    return true;
  })()`);
  await page.settled();
}

/** Drags `what`'s corner grip with the mouse to the bottom-right of the cell (col, row). */
async function cornerTo(page: Page, what: string, col: number, row: number) {
  const from = await page.still(`${what}.querySelector(${JSON.stringify(SEL.corner)})`);
  const to = await page.still(slot(col, row), 0.9, 0.9);
  assert.ok(from && to, "the corner and the cell");
  await page.cmd("Input.dispatchMouseEvent", { type: "mouseMoved", x: from[0], y: from[1] });
  await page.cmd("Input.dispatchMouseEvent", {
    type: "mousePressed",
    x: from[0],
    y: from[1],
    button: "left",
    buttons: 1,
    clickCount: 1,
  });
  for (let i = 1; i <= 8; i++) {
    const x = from[0] + ((to[0] - from[0]) * i) / 8,
      y = from[1] + ((to[1] - from[1]) * i) / 8;
    await page.cmd("Input.dispatchMouseEvent", { type: "mouseMoved", x, y, button: "left", buttons: 1 });
  }
  await page.cmd("Input.dispatchMouseEvent", {
    type: "mouseReleased",
    x: to[0],
    y: to[1],
    button: "left",
    buttons: 0,
    clickCount: 1,
  });
  await page.settled();
}

test("the Board of a full station, in light and dark, wide and narrow", { skip: missing, timeout: 240_000 }, () =>
  // a run of 2 s, ended: the same picture every time
  onBoard("board-shots", { ...FULL, run: { duration: 2 } }, async (page, shot) => {
    const { run, until, cmd, settled } = page;
    await until("every instrument", `document.querySelectorAll(${JSON.stringify(SEL.card)}).length === 7`);
    // the layout's places: the label, then the two readouts under it, the Scope large in its section
    assert.deepEqual(await area(page, "position"), { col: 0, row: 1, w: 1, h: 1 });
    assert.deepEqual(await area(page, "time"), { col: 1, row: 1, w: 1, h: 1 });
    assert.deepEqual(await area(page, "scope"), { col: 2, row: 1, w: 2, h: 2 });
    assert.equal(await run<number>(`document.querySelectorAll(${JSON.stringify(SEL.deco)}).length`), 3);
    // a run fills them: what each shows at its end
    await page.key("r", "KeyR", 82, CTRL);
    await until(
      "the run's values",
      `${card("position")}.querySelector("output")?.textContent.trim().match(/\\d/)`,
      30000,
    );
    await until(
      "the run's end",
      `![...document.querySelectorAll(".notch .key")].some((k) => k.textContent.trim() === "Stop")`,
      30000,
    );
    await sleep(500);
    for (const theme of ["light", "dark"]) {
      await run(`document.documentElement.dataset.theme = ${JSON.stringify(theme)}`);
      for (const width of [WIDE, NARROW]) {
        await cmd("Emulation.setDeviceMetricsOverride", { width, height: 900, deviceScaleFactor: 1, mobile: false });
        await settled();
        await sleep(300);
        if (width === NARROW) {
          // fewer columns: the cells flow into them in reading order, the rules and the section hidden
          const cols = await run<string>(
            `getComputedStyle(document.querySelector(${JSON.stringify(SEL.grid)})).gridTemplateColumns.split(" ").length`,
          );
          assert.ok(+cols < 6, `${width}: fewer columns (${cols})`);
        }
        await shot(`${theme}-${width}`);
        await arrange(page, true);
        await shot(`${theme}-${width}-arrange`);
        await arrange(page, false);
      }
    }
  }),
);

test(
  "arranging: a drag, the arrow keys, the sizes, a corner, the remove key and tabs",
  {
    skip: missing,
    timeout: 240_000,
  },
  () =>
    onBoard("board-arrange", FULL, async (page) => {
      const { run, until, mouse, key, settled } = page;
      await until("every instrument", `document.querySelectorAll(${JSON.stringify(SEL.card)}).length === 7`);
      // a window tall enough that the grid doesn't scroll: today's Board finds the cell under the pointer as if it never
      // scrolled (the kit's finds it in a scrolled one too)
      await page.cmd("Emulation.setDeviceMetricsOverride", {
        width: WIDE,
        height: 1400,
        deviceScaleFactor: 1,
        mobile: false,
      });
      await settled();
      await arrange(page, true);
      // cells to drop on, one row more than the layout needs
      assert.ok((await run<number>(`document.querySelectorAll(${JSON.stringify(SEL.slot)}).length`)) >= 6 * 5);

      // a drag: "time" to (5, 0)
      await dragTo(page, card("time"), 5, 0);
      assert.deepEqual(await area(page, "time"), { col: 5, row: 0, w: 1, h: 1 });
      // the arrow keys: focused, Left twice and Down once
      await run(`${card("time")}.focus()`);
      for (const k of ["ArrowLeft", "ArrowLeft", "ArrowDown"])
        await key(k, k, { ArrowLeft: 37, ArrowDown: 40 }[k] as number);
      await settled();
      assert.deepEqual(await area(page, "time"), { col: 3, row: 1, w: 1, h: 1 });
      // what it lands on makes way: "position" moved onto the Scope's cells pushes the Scope down
      await dragTo(page, card("position"), 2, 1);
      assert.deepEqual(await area(page, "position"), { col: 2, row: 1, w: 1, h: 1 });
      const scope = await area(page, "scope");
      assert.ok(
        scope.col > 2 || scope.col + scope.w <= 2 || scope.row > 1,
        `the Scope made way (${JSON.stringify(scope)})`,
      );

      // the sizes: S, M, L, XL of a readout
      const size = async (name: string, s: string) => {
        await mouse(
          `[...${card(name)}.querySelectorAll(${JSON.stringify(`${SEL.sizes} button`)})].find((b) => b.textContent.trim() === ${JSON.stringify(s)})`,
        );
        await settled();
      };
      for (const [s, w, h] of [
        ["M", 2, 1],
        ["L", 2, 2],
        ["XL", 3, 3],
        ["S", 1, 1],
      ] as const) {
        await size("time", s);
        const a = await area(page, "time");
        assert.deepEqual([a.w, a.h], [w, h], `time at ${s}`);
      }
      // a readout has no corner; a plot (the Graph) does, and takes any span up to the columns
      assert.equal(await run<boolean>(`!!${card("time")}.querySelector(${JSON.stringify(SEL.corner)})`), false);
      await dragTo(page, card("trace"), 0, 5);
      assert.deepEqual(await area(page, "trace"), { col: 0, row: 5, w: 2, h: 1 });
      await cornerTo(page, card("trace"), 3, 6);
      assert.deepEqual(await area(page, "trace"), { col: 0, row: 5, w: 4, h: 2 }, "the Graph's own span");
      assert.equal(
        await run<string>(
          `${card("trace")}.querySelector(${JSON.stringify(`${SEL.sizes} button[aria-checked="true"]`)})?.textContent`,
        ),
        "4×2",
        "its size reads as its span",
      );
      // and back to a size
      await size("trace", "M");
      assert.deepEqual(await area(page, "trace").then((a) => [a.w, a.h]), [2, 1]);

      // the remove key: a label added, picked, removed by its ×; another removed by Delete
      const decos = () => run<number>(`document.querySelectorAll(${JSON.stringify(SEL.deco)}).length`);
      const before = await decos();
      const add = (what: string) =>
        mouse(
          `[...document.querySelectorAll(".pg-board .board-arrange .key")].find((k) => k.textContent.trim() === ${JSON.stringify(what)})`,
        );
      await add("Label");
      await until("a new label", `document.querySelectorAll(${JSON.stringify(SEL.deco)}).length === ${before + 1}`);
      const last = `[...document.querySelectorAll(${JSON.stringify(`${SEL.deco}.board-deco-label`)})].at(-1)`;
      await mouse(last);
      await until("its tools", `${last}.querySelector(${JSON.stringify(SEL.remove)})`);
      await mouse(`${last}.querySelector(${JSON.stringify(SEL.remove)})`);
      await until("the label removed", `document.querySelectorAll(${JSON.stringify(SEL.deco)}).length === ${before}`);
      await add("Label");
      await until("a new label", `document.querySelectorAll(${JSON.stringify(SEL.deco)}).length === ${before + 1}`);
      await run(`${last}.focus()`);
      await key("Delete", "Delete", 46);
      await until(
        "the label removed by Delete",
        `document.querySelectorAll(${JSON.stringify(SEL.deco)}).length === ${before}`,
      );

      // tabs: a new one ("Tab 2", the page's first becomes "Main"), opened; an instrument moved to it from Main
      await add("Tab");
      await until(
        "the tab strip",
        `document.querySelector(${JSON.stringify(SEL.tabs)})?.querySelectorAll('[role="tab"]').length === 2`,
      );
      assert.deepEqual(
        await run<string[]>(
          `[...document.querySelector(${JSON.stringify(SEL.tabs)}).querySelectorAll('[role="tab"]')].map((t) => t.textContent.trim())`,
        ),
        ["Main", "Tab 2"],
      );
      await until("Tab 2 open, empty", `document.querySelectorAll(${JSON.stringify(SEL.card)}).length === 0`);
      const tab = (t: string) =>
        `[...document.querySelector(${JSON.stringify(SEL.tabs)}).querySelectorAll('[role="tab"]')].find((b) => b.textContent.trim() === ${JSON.stringify(t)})`;
      await mouse(tab("Main"));
      await until("Main again", `document.querySelectorAll(${JSON.stringify(SEL.card)}).length === 7`);
      // dragging "mode" shows "to Tab 2"; dropped there it leaves Main
      await run(`(async () => {
      const el = ${card("mode")}, dt = new DataTransfer(), r = el.getBoundingClientRect();
      el.dispatchEvent(new DragEvent("dragstart", { bubbles: true, cancelable: true, dataTransfer: dt, clientX: r.left + 10, clientY: r.top + 10 }));
      await new Promise((d) => setTimeout(d, 100));
      const to = document.querySelector(${JSON.stringify(SEL.tabDrop)});
      if (!to || to.textContent.trim() !== "to Tab 2") throw new Error("no drop on Tab 2: " + to?.textContent);
      to.dispatchEvent(new DragEvent("dragover", { bubbles: true, cancelable: true, dataTransfer: dt }));
      to.dispatchEvent(new DragEvent("drop", { bubbles: true, cancelable: true, dataTransfer: dt }));
      el.dispatchEvent(new DragEvent("dragend", { bubbles: true, cancelable: true, dataTransfer: dt }));
      return true;
    })()`);
      await until("mode left Main", `document.querySelectorAll(${JSON.stringify(SEL.card)}).length === 6`);
      await mouse(tab("Tab 2"));
      await until(
        "mode on Tab 2",
        `document.querySelectorAll(${JSON.stringify(SEL.card)}).length === 1 && ${card("mode")}`,
      );
      assert.deepEqual(await area(page, "mode"), { col: 0, row: 0, w: 2, h: 1 }); // a Choice is M

      // Done: the layout stays as arranged, without the cells to drop on
      await arrange(page, false);
      await mouse(tab("Main"));
      await until("Main", `document.querySelectorAll(${JSON.stringify(SEL.card)}).length === 6`);
      assert.equal(await run<number>(`document.querySelectorAll(${JSON.stringify(SEL.slot)}).length`), 0);
      assert.deepEqual(await area(page, "position"), { col: 2, row: 1, w: 1, h: 1 });
      assert.deepEqual(await area(page, "trace").then((a) => [a.w, a.h]), [2, 1]);
    }),
);

test("the empty Board says how to fill it; Arrange still shows its cells", { skip: missing, timeout: 180_000 }, () =>
  onBoard(
    "board-empty",
    {
      paperboat: 1,
      station: { name: "scratchpad" },
      flow: { nodes: [{ id: "wave", type: "sine", pos: [0, 0] }], edges: [] },
    },
    async (page, shot) => {
      const { run, until } = page;
      await until("the empty state", `document.querySelector(${JSON.stringify(SEL.empty)})`);
      assert.match(
        await run<string>(`document.querySelector(${JSON.stringify(SEL.empty)}).textContent`),
        /Add a monitor block/,
      );
      assert.equal(await run<boolean>(`!!document.querySelector(${JSON.stringify(SEL.grid)})`), false);
      for (const theme of ["light", "dark"]) {
        await run(`document.documentElement.dataset.theme = ${JSON.stringify(theme)}`);
        await shot(`empty-${theme}`);
      }
      await arrange(page, true);
      assert.equal(await run<boolean>(`!!document.querySelector(${JSON.stringify(SEL.empty)})`), false);
      assert.ok((await run<number>(`document.querySelectorAll(${JSON.stringify(SEL.slot)}).length`)) >= 6);
    },
  ),
);

test("the instruments follow a run live", { skip: missing, timeout: 180_000 }, () =>
  onBoard("board-live", FULL, async (page) => {
    const { run, until } = page;
    await until("every instrument", `document.querySelectorAll(${JSON.stringify(SEL.card)}).length === 7`);
    // before a run: idle
    assert.equal(
      await run<boolean>(`${card("position")}.querySelector(".instrument").classList.contains("idle")`),
      true,
    );
    await page.key("r", "KeyR", 82, CTRL);
    const value = (n: string) => run<string>(`${card(n)}.querySelector("output")?.textContent.trim() ?? ""`);
    await until("a value", `${card("time")}.querySelector("output")?.textContent.trim().match(/\\d/)`, 30000);
    // the ramp's readout climbs while the run goes on, and the label's {position:.2f} follows the sine
    const seen = new Set<string>(),
      labels = new Set<string>();
    for (let i = 0; i < 20 && (seen.size < 3 || labels.size < 2); i++) {
      seen.add(await value("time"));
      labels.add(await run<string>(`document.querySelector(".pg-board .board-deco-label")?.textContent ?? ""`));
      await sleep(250);
    }
    assert.ok(seen.size >= 3, `the ramp's readout changed (${[...seen]})`);
    assert.ok(labels.size >= 2, `the label's value changed (${[...labels]})`);
    assert.equal(
      await run<boolean>(`${card("position")}.querySelector(".instrument").classList.contains("idle")`),
      false,
    );
    // the plots draw: the Scope's canvas and the Graph's
    await until("the Scope's trace", `${card("scope")}.querySelector("canvas")`);
    await until("the Graph's trace", `${card("trace")}.querySelector("svg :is(polyline, path)")`);
  }),
);
