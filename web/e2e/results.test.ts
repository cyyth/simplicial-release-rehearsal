// End to end: Save results (simplicial#466, the results format's stage 11). A flow on the scratchpad with a Scope and
// a Display, its Board layout saved before stage 11 with the Scope's settings in it (a 2 s window, no grid, input b
// hidden): the Scope keeps them; its cursors, zoom tool and trigger work on the Board; Run › Save results (Ctrl Alt S)
// writes every monitor's results into the folder; the Scope's ⋯ › Export › Save results… writes its own monitor's,
// over the time it shows, without the flow's variables and the station's props. Each file is read back by the kit's
// reader (web/scripts/results-read.ts --json).
import assert from "node:assert/strict";
import { spawnSync } from "node:child_process";
import fs from "node:fs";
import path from "node:path";
import { test } from "node:test";
import { missing, ROOT, type Page, startApp, tempDir, testEnv, waitFor } from "./harness.ts";

const ALT = 1,
  CTRL = 2;

const FLOW = {
  paperboat: 1,
  station: { name: "scratchpad" },
  flow: {
    nodes: [
      { id: "wave", type: "sine", pos: [0, 0] },
      { id: "ramp", type: "ramp", pos: [0, 160] },
      { id: "scope", type: "scope", pos: [300, 0] },
      { id: "time", type: "display", pos: [300, 200] },
    ],
    edges: [
      { from: ["wave", "y"], to: ["scope", "a"] },
      { from: ["ramp", "y"], to: ["scope", "b"] },
      { from: ["ramp", "y"], to: ["time", "in"] },
    ],
  },
  // a layout as Simplicial saved it before stage 11: the Scope's settings as they were
  board: {
    columns: 6,
    instruments: [
      {
        block: "scope",
        size: "large",
        at: [0, 0],
        settings: { timeSpanMode: "tracking", window: 2, grid: false, hidden: ["b"] },
      },
      { block: "time", at: [4, 0] },
    ],
  },
  run: { duration: 3, speed: 1 },
};

type Read = { signals: string[]; rows: number; start?: number; stop?: number; parameters: string[] };
/** The file as the kit's reader reads it: it fails on a wrong hash, a short row or a missing stop. */
function readBack(file: string): Read {
  const r = spawnSync(
    process.execPath,
    ["--import", "./web/scripts/kit.ts", "web/scripts/results-read.ts", "--json", file],
    { cwd: ROOT, encoding: "utf8" },
  );
  assert.equal(r.status, 0, `the kit reads ${file}: ${r.stderr}`);
  return JSON.parse(r.stdout.trim().split("\n").at(-1)!) as Read;
}

const SCOPE = `document.querySelector(".pg-board figure.scope")`;
const setName = (page: Page, value: string) =>
  page.run(`(() => { const i = document.querySelector('.save-results input[aria-label="Name"]');
    Object.getOwnPropertyDescriptor(HTMLInputElement.prototype, "value").set.call(i, ${JSON.stringify(value)});
    i.dispatchEvent(new Event("input", { bubbles: true })); })()`);
const checked = (page: Page, label: string) =>
  page.run<boolean>(
    `[...document.querySelectorAll(".save-results label")].find((l) => l.textContent.trim().startsWith(${JSON.stringify(label)}))?.querySelector("input")?.checked ?? null`,
  );

test("Save results: the run's results saved and read back; the Scope's settings, zoom, cursors and trigger", {
  skip: missing,
  timeout: 240_000,
}, async () => {
  const tmp = tempDir("results");
  const folder = path.join(tmp, "flows"),
    home = path.join(tmp, "home");
  fs.mkdirSync(folder);
  fs.mkdirSync(home);
  fs.writeFileSync(path.join(folder, "motor.psf"), JSON.stringify(FLOW));
  fs.writeFileSync(path.join(home, "settings.json"), JSON.stringify({ version: 1, theme: "light", scale: 1 }));
  const app = await startApp(tmp, { folder, env: testEnv(tmp, { HOME: home }) });
  const { page } = app;
  const { run, until, click } = page;
  try {
    await page.cmd("Page.navigate", { url: app.url("motor.psf") });
    await until("the flow", `document.querySelector(".pg-flow .sum")?.textContent.startsWith("motor.psf")`, 40000);
    await page.key("3", "Digit3", 51, ALT); // the Board
    await until("the Board in view", `!document.querySelector(".pg-board").inert`);
    await until("the Scope", SCOPE);

    // before a run Save results says why it can't
    await page.key("s", "KeyS", 83, CTRL | ALT);
    assert.equal(await run<boolean>(`!!document.querySelector(".save-results")`), false, "no dialog without a run");

    await page.key("r", "KeyR", 82, CTRL);
    await until("the run's end", `document.querySelector(".run-state")?.dataset.status === "done"`, 60000);

    // the layout's Scope settings, read as they were saved: input b hidden, no grid, a 2 s window
    await until("the Scope's legend", `${SCOPE}.querySelector(".scope-legend .scope-entry")`);
    assert.equal(await run<number>(`${SCOPE}.querySelectorAll(".scope-legend .scope-entry.off").length`), 1);
    await click(".pg-board .scope-keys button", "⋯");
    await until("the Scope's ⋯", `${SCOPE}.querySelector(".scope-pop")`);
    assert.equal(await run<string>(`${SCOPE}.querySelector('.scope-pop input[type="number"]').value`), "2");
    assert.equal(
      await run<boolean>(
        `[...${SCOPE}.querySelectorAll(".scope-pop label")].find((l) => l.textContent.trim() === "grid").querySelector("input").checked`,
      ),
      false,
    );
    // its Export is the kit's, with Save results… in place of the plot's Results items
    const items = await run<string[]>(
      `[...${SCOPE}.querySelectorAll(".scope-pop .opt")].map((b) => b.textContent.trim())`,
    );
    for (const item of ["Save results… Ctrl Alt S", "CSV, all", "MAT…", "Picture, PNG", "Copy picture Ctrl Shift C"])
      assert.ok(items.includes(item), `${item} in the Scope's Export (${items})`);
    assert.equal(
      items.some((i) => i.startsWith("Results")),
      false,
    );
    await click(".pg-board .scope-keys button", "⋯");
    await until("the Scope's ⋯ closed", `!${SCOPE}.querySelector(".scope-pop")`);

    // the Scope on the Board: C its cursors and readout, Z the zoom tool (Esc back), T its trigger
    const press = async (key: string, code: string, vk: number) => {
      await run(`${SCOPE}.focus()`);
      await page.key(key, code, vk);
    };
    await press("c", "KeyC", 67);
    await until("the cursors' readout", `${SCOPE}.querySelector(".scope-readout")`);
    await press("c", "KeyC", 67);
    await until("no readout", `!${SCOPE}.querySelector(".scope-readout")`);
    await press("z", "KeyZ", 90);
    await until("the zoom tool", `${SCOPE}.querySelector(".scope-plot.tool-zoom")`);
    await press("Escape", "Escape", 27);
    await until("back to pan", `!${SCOPE}.querySelector(".scope-plot.tool-zoom")`);
    // the trigger key, or (a narrow caption folds it) ⋯'s trigger: on or not
    const triggerKey = `[...${SCOPE}.querySelectorAll(".scope-keys button")].find((b) => b.textContent.trim() === "trigger")`;
    const triggerOn = async () => {
      if (await run<boolean>(`!!${triggerKey}`))
        return run<boolean>(`${triggerKey}.getAttribute("aria-pressed") === "true"`);
      await click(".pg-board .scope-keys button", "⋯");
      await until("the Scope's ⋯", `${SCOPE}.querySelector(".scope-pop")`);
      const on = await run<boolean>(
        `[...${SCOPE}.querySelectorAll(".scope-pop .opt")].find((b) => b.textContent.trim() === "trigger").classList.contains("on")`,
      );
      await click(".pg-board .scope-keys button", "⋯");
      await until("the Scope's ⋯ closed", `!${SCOPE}.querySelector(".scope-pop")`);
      return on;
    };
    const triggerMenu = async () => {
      await press("t", "KeyT", 84);
      await until("the trigger's menu", `${SCOPE}.querySelector('.scope-pop[aria-label="Trigger"]')`);
    };
    await triggerMenu();
    await click(".pg-board .scope-pop .opt", "rising");
    await waitFor("the trigger on", () => triggerOn());
    if (!(await run<boolean>(`!!${SCOPE}.querySelector('.scope-pop[aria-label="Trigger"]')`))) await triggerMenu();
    await click(".pg-board .scope-pop .opt", "No trigger");
    await waitFor("the trigger off", async () => !(await triggerOn()));

    // Run › Save results (Ctrl Alt S): every monitor, the whole run, into the folder
    await page.key("s", "KeyS", 83, CTRL | ALT);
    await until("Save results", `document.querySelector(".save-results")`);
    assert.equal(
      await run<string>(`document.querySelector('.save-results input[aria-label="Name"]').value`),
      "runs/motor.pbr",
    );
    assert.equal(await checked(page, "Every monitor"), true);
    assert.equal(await checked(page, "Only the visible range"), null, "no range from the notch");
    await click(".save-results .key", "Save");
    const whole = path.join(folder, "runs", "motor.pbr");
    await waitFor("the results file", () => fs.existsSync(whole), 20000);
    await until("the dialog closed", `!document.querySelector(".save-results")`);
    await until(
      "the toast",
      `[...document.querySelectorAll(".toast")].some((t) => t.textContent.includes("Saved runs/motor.pbr"))`,
    );
    const all = readBack(whole);
    assert.deepEqual(all.signals.filter((s) => s.startsWith("scope")).sort(), ["scope.a", "scope.b"]);
    assert.ok(
      all.signals.some((s) => s.startsWith("time")),
      `the Display's too (${all.signals})`,
    );
    assert.ok(all.rows > 10, `every sample (${all.rows} rows)`);

    // the Scope's ⋯ › Export › Save results…, zoomed in: its monitor, the time it shows, no variables or props
    const box = await run<{ x: number; y: number; w: number; h: number }>(
      `(() => { const r = ${SCOPE}.querySelector(".u-over").getBoundingClientRect(); return { x: r.x, y: r.y, w: r.width, h: r.height }; })()`,
    );
    await page.cmd("Input.dispatchMouseEvent", {
      type: "mouseWheel",
      x: box.x + box.w / 2,
      y: box.y + box.h / 2,
      deltaX: 0,
      deltaY: -200,
      modifiers: CTRL,
    });
    await click(".pg-board .scope-keys button", "⋯");
    await until("the Scope's ⋯", `${SCOPE}.querySelector(".scope-pop")`);
    await click(".pg-board .scope-pop .opt", "Save results…");
    await until("Save results", `document.querySelector(".save-results")`);
    assert.equal(await checked(page, "Every monitor"), false);
    assert.deepEqual(
      await run<string[]>(
        `[...document.querySelectorAll('.save-results [aria-label="Monitors"] label')].filter((l) => l.querySelector("input").checked).map((l) => l.textContent.trim())`,
      ),
      ["scope"],
    );
    await setName(page, "runs/motor-detail.pbr");
    await click(".save-results label", "Only the visible range");
    await click(".save-results label", "Variables and the station's props");
    assert.equal(await checked(page, "Only the visible range"), true);
    assert.equal(await checked(page, "Variables and the station's props"), false);
    await click(".save-results .key", "Save");
    const detail = path.join(folder, "runs", "motor-detail.pbr");
    await waitFor("the detail file", () => fs.existsSync(detail), 20000);
    await until("the dialog closed", `!document.querySelector(".save-results")`);
    const some = readBack(detail);
    assert.deepEqual(some.signals, ["scope.a", "scope.b"]);
    assert.ok(some.rows < all.rows, `the time shown only (${some.rows} of ${all.rows} rows)`);
    assert.ok(typeof some.start === "number" && typeof some.stop === "number" && some.stop - some.start < 3);
    assert.equal(
      some.parameters.some((k) => k === "variable" || k === "prop"),
      false,
    );
    assert.deepEqual(page.errors, []);
  } finally {
    await app.stop();
  }
});
