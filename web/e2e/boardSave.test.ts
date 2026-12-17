// End to end: the Board's layout is the flow's (the figure Board's build plan, julix#224, stage 2: Simplicial on the
// kit's Board, its layout in the flow file). Arranging marks the flow changed, Save writes the layout in the .psf, and
// opened again the layout is back; nothing is kept in the browser. A flow with no layout takes the one the browser kept
// for its station before (`paperboat.board:<station>`) when it names the flow's monitors, and it is gone once saved. And the kit's Board finds the cell under
// the pointer in a Board scrolled down (the old one found it as if it never scrolled: simplicial#529).
import assert from "node:assert/strict";
import fs from "node:fs";
import path from "node:path";
import { test } from "node:test";
import { missing, type Page, startApp, tempDir, testEnv } from "./harness.ts";

const SEL = {
  card: ".pg-board .board-grid > .board-cell",
  slot: ".pg-board .board-grid > .board-slot",
  grid: ".pg-board .board-grid",
  arrangeBar: ".pg-board .board-arrange",
  name: "figcaption b",
};
const CTRL = 2;
const KEY = "paperboat.board:scratchpad";

/** Two readouts, a Graph and a Scope on the scratchpad, wired to a sine and a ramp; `board`, the flow's layout. */
const flow = (board?: object) => ({
  paperboat: 1,
  station: { name: "scratchpad" },
  flow: {
    nodes: [
      { id: "wave", type: "sine", pos: [0, 0] },
      { id: "ramp", type: "ramp", pos: [0, 160] },
      { id: "position", type: "display", pos: [400, 0] },
      { id: "time", type: "display", pos: [400, 80] },
      { id: "trace", type: "graph", pos: [600, 0] },
      { id: "scope", type: "scope", pos: [600, 160] },
    ],
    edges: [
      { from: ["wave", "y"], to: ["position", "in"] },
      { from: ["ramp", "y"], to: ["time", "in"] },
      { from: ["wave", "y"], to: ["trace", "in"] },
      { from: ["wave", "y"], to: ["scope", "a"] },
    ],
  },
  ...(board ? { board } : {}),
});
const OWN = { columns: 6, instruments: [{ block: "scope", size: "large", at: [4, 0] }] };

type Cell = { col: number; row: number; w: number; h: number };
const card = (name: string) =>
  `[...document.querySelectorAll(${JSON.stringify(SEL.card)})].find((c) => c.querySelector(${JSON.stringify(SEL.name)})?.textContent.trim() === ${JSON.stringify(name)})`;
const slot = (col: number, row: number) =>
  `[...document.querySelectorAll(${JSON.stringify(SEL.slot)})].find((s) => { const g = getComputedStyle(s); return +g.gridColumnStart === ${col + 1} && +g.gridRowStart === ${row + 1}; })`;
const area = (page: Page, name: string) =>
  page.run<Cell>(`(() => { const s = getComputedStyle(${card(name)});
    const span = (end, start) => /span (\\d+)/.test(end) ? +end.match(/span (\\d+)/)[1] : +end - +start;
    return { col: +s.gridColumnStart - 1, row: +s.gridRowStart - 1, w: span(s.gridColumnEnd, s.gridColumnStart), h: span(s.gridRowEnd, s.gridRowStart) }; })()`);
const stored = (page: Page) => page.run<string | null>(`localStorage.getItem(${JSON.stringify(KEY)})`);
const dirty = (page: Page) => page.run<boolean>(`!!document.querySelector(".pg-flow .dirty")`);

/** The folder with `files` (name → flow) and the app on it; `body` drives it. */
async function inFolder(
  name: string,
  files: Record<string, object>,
  body: (page: Page, open: (f: string) => Promise<void>, folder: string) => Promise<void>,
) {
  const tmp = tempDir(name);
  const folder = path.join(tmp, "flows"),
    home = path.join(tmp, "home");
  fs.mkdirSync(folder);
  fs.mkdirSync(home);
  for (const [f, doc] of Object.entries(files)) fs.writeFileSync(path.join(folder, f), JSON.stringify(doc));
  fs.writeFileSync(path.join(home, "settings.json"), JSON.stringify({ version: 1, theme: "light", scale: 1 }));
  const app = await startApp(tmp, { folder, env: testEnv(tmp, { HOME: home }) });
  const { page } = app;
  /** `f` opened in the page (loaded afresh), its Board shown (Alt 3) with every instrument. */
  const open = async (f: string) => {
    await page.cmd("Page.navigate", { url: app.url(f) });
    await page.until(
      `${f} open`,
      `document.querySelector(".pg-flow .sum")?.textContent.startsWith(${JSON.stringify(f)})`,
      40000,
    );
    await page.key("3", "Digit3", 51, 1);
    await page.until("the Board in view", `!document.querySelector(".pg-board").inert`);
    await page.until("every instrument", `document.querySelectorAll(${JSON.stringify(SEL.card)}).length === 4`);
    await page.settled();
  };
  try {
    await page.cmd("Emulation.setDeviceMetricsOverride", {
      width: 1440,
      height: 1100,
      deviceScaleFactor: 1,
      mobile: false,
    });
    await body(page, open, folder);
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

/** A drag of the card `name` to the cell (col, row), as the browser's drag and drop sends it, grabbed at its top-left
 *  cell and dropped 10 px into the cell. */
async function dragTo(page: Page, name: string, col: number, row: number) {
  await page.run(`(async () => {
    const el = ${card(name)}, to = ${slot(col, row)}, grid = document.querySelector(${JSON.stringify(SEL.grid)});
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

test(
  "arrange, save, reopen: the layout is back, kept in the flow file and not in the browser",
  { skip: missing, timeout: 240_000 },
  () =>
    inFolder("board-save", { "board.psf": flow(OWN) }, async (page, open, folder) => {
      const { until, key } = page;
      await open("board.psf");
      // the flow's own layout: the Scope large at (4, 0)
      assert.deepEqual(await area(page, "scope"), { col: 4, row: 0, w: 2, h: 2 });
      assert.equal(await dirty(page), false);
      // arranged: "time" moved to (3, 2), the Graph ("trace") made L
      await arrange(page, true);
      await dragTo(page, "time", 3, 2);
      await page.mouse(
        `[...${card("trace")}.querySelectorAll(".board-cell-tools .seg button")].find((b) => b.textContent.trim() === "L")`,
      );
      await page.settled();
      await arrange(page, false);
      const arranged = {
        time: await area(page, "time"),
        trace: await area(page, "trace"),
        scope: await area(page, "scope"),
      };
      assert.deepEqual(arranged.time, { col: 3, row: 2, w: 1, h: 1 });
      assert.deepEqual([arranged.trace.w, arranged.trace.h], [2, 2]);
      // a change to the flow: marked unsaved; nothing in the browser
      await until("the flow marked changed", `!!document.querySelector(".pg-flow .dirty")`);
      assert.equal(await stored(page), null);
      // Save writes the layout in the .psf
      await key("s", "KeyS", 83, CTRL);
      await until("the save", `!document.querySelector(".pg-flow .dirty")`);
      const saved = JSON.parse(fs.readFileSync(path.join(folder, "board.psf"), "utf8"));
      const time = saved.board.instruments.find((i: { block: string }) => i.block === "time");
      assert.deepEqual(time.at, [3, 2]);
      assert.equal(saved.board.instruments.find((i: { block: string }) => i.block === "trace").size, "large");
      assert.equal(await stored(page), null);
      // opened again (the page loaded afresh): the layout is back, saved
      await open("board.psf");
      assert.deepEqual(
        { time: await area(page, "time"), trace: await area(page, "trace"), scope: await area(page, "scope") },
        arranged,
      );
      assert.equal(await dirty(page), false);
    }),
);

test(
  "a flow with no layout takes the browser's old one for its station when it is the flow's, and it stays until saved",
  { skip: missing, timeout: 240_000 },
  () =>
    inFolder(
      "board-browser",
      { "own.psf": flow(OWN), "none.psf": flow(), "other.psf": flow() },
      async (page, open, folder) => {
        const { until, key, run } = page;
        const put = (layout: object) =>
          run(`localStorage.setItem(${JSON.stringify(KEY)}, ${JSON.stringify(JSON.stringify(layout))})`);
        // a flow with its own layout: the browser's old copy (put there now, as the Board kept it before) stays
        await open("own.psf");
        const old = { columns: 6, instruments: [{ block: "time", size: "large", at: [2, 1] }] };
        await put(old);
        await open("own.psf");
        assert.deepEqual(await area(page, "scope"), { col: 4, row: 0, w: 2, h: 2 });
        assert.deepEqual(await area(page, "time").then((a) => [a.w, a.h]), [1, 1]);
        assert.notEqual(await stored(page), null);
        // another flow's copy (it names no monitor of this one): the automatic layout, not changed, the copy left
        const foreign = { columns: 4, instruments: [{ block: "ghost", at: [0, 0] }] };
        await put(foreign);
        await open("none.psf");
        assert.deepEqual(await area(page, "time").then((a) => [a.w, a.h]), [1, 1]);
        assert.equal(await dirty(page), false);
        assert.deepEqual(JSON.parse((await stored(page)) ?? "null"), foreign);
        // this flow's: shown, marked changed (to be saved), and still in the browser
        await put(old);
        await open("none.psf");
        assert.deepEqual(await area(page, "time"), { col: 2, row: 1, w: 2, h: 2 });
        await until("the flow marked changed", `!!document.querySelector(".pg-flow .dirty")`);
        assert.notEqual(await stored(page), null);
        // not saved, another flow opened (its unsaved work not offered back): the copy is still there for it
        await run(`localStorage.removeItem("simplicial.autosave:scratchpad")`);
        await open("other.psf");
        assert.deepEqual(await area(page, "time"), { col: 2, row: 1, w: 2, h: 2 });
        // saved: the layout is the file's, and the copy is gone
        await until("the flow marked changed", `!!document.querySelector(".pg-flow .dirty")`); // a beat after the layout
        await key("s", "KeyS", 83, CTRL);
        await until("the save", `!document.querySelector(".pg-flow .dirty")`);
        const saved = JSON.parse(fs.readFileSync(path.join(folder, "other.psf"), "utf8"));
        assert.deepEqual(saved.board.instruments, old.instruments);
        assert.equal(await stored(page), null);
      },
    ),
);

test(
  "a malformed board key opens the flow with the automatic layout, and says so once",
  { skip: missing, timeout: 240_000 },
  () =>
    inFolder(
      "board-malformed",
      {
        "text.psf": flow("x" as unknown as object),
        "list.psf": flow({ instruments: "nope" }),
        "span.psf": flow({ instruments: [{ block: "time", span: [0, -1] }] }),
        "deco.psf": flow({ decorations: [null] }),
      },
      async (page, open) => {
        for (const f of ["text.psf", "list.psf", "span.psf", "deco.psf"]) {
          await open(f);
          assert.deepEqual(await area(page, "time").then((a) => [a.w, a.h]), [1, 1], f);
          const said = await page.run<number>(
            `[...document.querySelectorAll(".toast")].filter((t) => t.textContent.includes("automatic Board")).length`,
          );
          assert.equal(said, 1, f);
        }
      },
    ),
);

test("a drop in a Board scrolled down lands on the cell under the pointer", { skip: missing, timeout: 240_000 }, () =>
  inFolder("board-scrolled", { "board.psf": flow(OWN) }, async (page, open) => {
    const { run } = page;
    await open("board.psf");
    // a short window: the grid scrolls
    await page.cmd("Emulation.setDeviceMetricsOverride", {
      width: 1440,
      height: 520,
      deviceScaleFactor: 1,
      mobile: false,
    });
    await page.settled();
    await arrange(page, true);
    // the trace to row 4 (out of view), then scrolled down to it and dragged to (0, 5), under the pointer
    for (const row of [2, 3, 4]) await dragTo(page, "trace", 0, row); // Arrange shows one row more than is used
    assert.deepEqual(await area(page, "trace").then((a) => [a.col, a.row]), [0, 4]);
    await run(
      `(() => { const g = document.querySelector(${JSON.stringify(SEL.grid)}); g.scrollTop = g.scrollHeight; })()`,
    );
    await page.settled();
    assert.ok((await run<number>(`document.querySelector(${JSON.stringify(SEL.grid)}).scrollTop`)) > 100, "scrolled");
    await dragTo(page, "trace", 0, 5);
    assert.deepEqual(await area(page, "trace").then((a) => [a.col, a.row]), [0, 5]);
    await page.run(`document.querySelectorAll(".toast").forEach((t) => t.remove())`);
  }),
);
