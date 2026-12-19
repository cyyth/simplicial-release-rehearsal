// Commander keeps the Board below the editing pages; its kit Split gutter resizes that drawer without changing the
// Station/Flow layout, and the saved height remains available when the Board is hidden or no station is connected.
import assert from "node:assert/strict";
import fs from "node:fs";
import path from "node:path";
import { test } from "node:test";
import { missing, startApp, tempDir, testEnv, type Page } from "./harness.ts";
import { SOLVER, skip } from "./solverStation.ts";

const KEY = "paperboat.height:simplicial.commander.board";
const PAGES_MIN = 240;
const METRICS = `(() => {
  const box = (el) => { const r = el.getBoundingClientRect(); return { x: r.x, y: r.y, w: r.width, h: r.height }; };
  const handle = document.querySelector(".commander-board-split .split-handle");
  return {
    viewport: window.innerHeight,
    size: Number(handle?.getAttribute("aria-valuenow")),
    min: Number(handle?.getAttribute("aria-valuemin")),
    max: Number(handle?.getAttribute("aria-valuemax")),
    total: box(document.querySelector(".commander-board-split")).h,
    handle: box(handle),
    board: box(document.querySelector(".pg-board > .panel")),
    pages: box(document.querySelector(".commander-pages")),
    station: document.querySelector(".pg-station") ? box(document.querySelector(".pg-station")) : null,
    flow: box(document.querySelector(".pg-flow")),
    vars: box(document.querySelector('.main > .panel[aria-label="Variables"]')),
    stored: JSON.parse(localStorage.getItem("paperboat.height:simplicial.commander.board") ?? "null"),
  };
})()`;

type Metrics = {
  viewport: number;
  size: number;
  min: number;
  max: number;
  total: number;
  handle: { h: number };
  board: { h: number };
  pages: { h: number };
  station: { w: number } | null;
  flow: { w: number };
  vars: { w: number };
  stored: number | null;
};

async function drag(page: Page, selector: string, dx: number, dy: number) {
  const at = await page.still(selector);
  assert.ok(at, `the divider is visible: ${selector}`);
  await page.cmd("Input.dispatchMouseEvent", { type: "mouseMoved", x: at[0], y: at[1] });
  await page.cmd("Input.dispatchMouseEvent", {
    type: "mousePressed",
    x: at[0],
    y: at[1],
    button: "left",
    buttons: 1,
  });
  await page.cmd("Input.dispatchMouseEvent", {
    type: "mouseMoved",
    x: at[0] + dx,
    y: at[1] + dy,
    button: "left",
    buttons: 1,
  });
  await page.cmd("Input.dispatchMouseEvent", {
    type: "mouseReleased",
    x: at[0] + dx,
    y: at[1] + dy,
    button: "left",
  });
}

async function checkShortWindows(page: Page, desired: number) {
  const { cmd, run, until, settled } = page;
  for (const height of [650, 520]) {
    await cmd("Emulation.setDeviceMetricsOverride", {
      width: 1440,
      height,
      deviceScaleFactor: 1,
      mobile: false,
    });
    await until(
      `the Board to fit a ${height}px window`,
      `(() => {
        const handle = document.querySelector(".commander-board-split .split-handle");
        const size = Number(handle?.getAttribute("aria-valuenow"));
        const max = Number(handle?.getAttribute("aria-valuemax"));
        const board = document.querySelector(".pg-board > .panel");
        return window.innerHeight === ${height} && size <= max && Math.abs(board.getBoundingClientRect().height - size) < 1;
      })()`,
    );
    await settled();
    const short = await run<Metrics>(METRICS);
    assert.equal(short.viewport, height);
    assert.ok(short.max < desired, `the ${height}px window caps the saved Board height`);
    assert.ok(short.size <= short.max, `the Board stays under the advertised ${height}px limit`);
    assert.equal(short.board.h, short.size, "the Board panel follows its controlled size");
    assert.ok(short.pages.h > 0, "the editing pages remain available while the Board is constrained");
    assert.equal(short.stored, desired, "viewport constraints do not overwrite the saved Board height");
    if (height === 650) {
      assert.ok(
        short.total >= short.min + PAGES_MIN + short.handle.h,
        "the split has room for both pane minima and its measured gutter",
      );
      assert.equal(
        short.max,
        Math.max(short.min, Math.min(Math.floor(short.total * 0.6), short.total - PAGES_MIN - short.handle.h)),
        "the advertised maximum reserves the editing minimum and actual gutter",
      );
      assert.equal(short.size, short.max, "the Board uses all remaining space without reducing the page minimum");
      assert.ok(short.pages.h >= PAGES_MIN, `editing pages are ${short.pages.h}px, below their ${PAGES_MIN}px minimum`);
    } else {
      assert.ok(
        short.total < short.min + PAGES_MIN + short.handle.h,
        "this shorter window cannot fit both pane minima and its measured gutter",
      );
      assert.equal(short.size, short.min, "the Board keeps its own minimum when both pane minima cannot fit");
    }
  }

  await cmd("Emulation.setDeviceMetricsOverride", {
    width: 1440,
    height: 900,
    deviceScaleFactor: 1,
    mobile: false,
  });
  await until(
    "the Board to restore its saved height",
    `Number(document.querySelector(".commander-board-split .split-handle")?.getAttribute("aria-valuenow")) === ${desired}`,
  );
  await settled();
  const restored = await run<Metrics>(METRICS);
  assert.equal(restored.board.h, desired, "the Board restores its saved size after the window grows");
  assert.equal(restored.stored, desired);
}

test("Commander resizes the Board with the shared gutter with and without a station", {
  skip,
  timeout: 180_000,
}, async () => {
  const tmp = tempDir("commander-resize");
  const folder = path.join(tmp, "work"),
    home = path.join(tmp, "home");
  fs.mkdirSync(home);
  fs.mkdirSync(folder);
  fs.writeFileSync(
    path.join(folder, "one.psf"),
    `${JSON.stringify({ paperboat: 1, station: { name: "solver-station" }, flow: { nodes: [], edges: [] } })}\n`,
  );
  fs.writeFileSync(path.join(home, "settings.json"), JSON.stringify({ version: 1, theme: "light", scale: 1 }));
  const app = await startApp(tmp, { folder, env: testEnv(tmp, { HOME: home }), station: { bin: SOLVER } });
  const { page } = app;
  try {
    const { cmd, run, until, settled, key, mouse } = page;
    await cmd("Emulation.setDeviceMetricsOverride", {
      width: 1440,
      height: 900,
      deviceScaleFactor: 1,
      mobile: false,
    });
    await cmd("Page.navigate", { url: app.url("one.psf") });
    await until("the flow", `document.querySelector(".pg-flow .sum")?.textContent.startsWith("one.psf")`);
    await until("the Station page", `!!document.querySelector(".pg-station")`);
    await key("m", "KeyM", 77, 1);
    await until("Commander", `document.querySelector(".win").dataset.mode === "commander"`);
    await settled();
    await until(
      "the Board's available height",
      `Number(document.querySelector(".commander-board-split .split-handle")?.getAttribute("aria-valuemax")) > 330`,
    );

    const before = await run<Metrics>(METRICS);
    assert.equal(before.size, 330, "the Board starts at its default height");
    assert.ok(before.station && before.station.w > 0, "the Station page is shown beside Flow");
    assert.ok(before.max > before.size, "the mounted Station page lets the Board grow beyond its default height");
    const variableHandle = `document.querySelector('.panel-handle[aria-label="Variables width"]')`;
    assert.ok(await run<boolean>(`!!${variableHandle}`), "the Variables panel has its kit width handle");
    await drag(page, variableHandle, 48, 0);
    await settled();
    assert.equal(
      await run<number>(
        `Number(document.querySelector('.panel[aria-label="Variables"]').getBoundingClientRect().width)`,
      ),
      before.vars.w - 48,
      "the Variables width still follows its kit handle",
    );
    await mouse(variableHandle, 2);
    await settled();
    const beforeBoard = await run<Metrics>(METRICS);
    assert.equal(beforeBoard.vars.w, before.vars.w, "double-click restores the Variables width");

    const handle = `document.querySelector(".commander-board-split .split-handle")`;
    const growBy = Math.min(96, beforeBoard.max - beforeBoard.size);
    assert.ok(growBy > 0, "the Board has room to grow");
    await drag(page, handle, 0, -growBy);
    await settled();

    const resized = await run<Metrics>(METRICS);
    assert.equal(
      resized.size,
      beforeBoard.size + growBy,
      "dragging the gutter grows the Board by the pointer distance",
    );
    assert.equal(resized.board.h, resized.size, "the Board panel follows the divider");
    assert.ok(resized.pages.h < beforeBoard.pages.h, "the editing pages give room to the Board");
    assert.equal(resized.station?.w, beforeBoard.station?.w, "the Station and Flow split keeps its layout");
    assert.equal(resized.flow.w, beforeBoard.flow.w, "the Station and Flow split keeps its layout");
    assert.equal(JSON.parse(await run<string>(`localStorage.getItem(${JSON.stringify(KEY)})`)), resized.size);

    await checkShortWindows(page, resized.size);

    await run(`${handle}.focus()`);
    await key("Home", "Home", 36);
    await settled();
    const minimum = await run<Metrics>(METRICS);
    assert.equal(minimum.size, minimum.min, "Home reaches the minimum height");
    assert.equal(minimum.board.h, minimum.size, "the Board follows its minimum");
    await key("End", "End", 35);
    await settled();
    const maximum = await run<Metrics>(METRICS);
    assert.equal(maximum.size, maximum.max, "End reaches the available maximum height");
    assert.equal(maximum.board.h, maximum.size, "the Board follows its maximum");

    await mouse(`document.querySelector('.pg-board .hide-key')`);
    await settled();
    assert.ok(await run<boolean>(`document.querySelector(".win").classList.contains("hide-bd")`));
    assert.equal(await run<number>(`document.querySelector(".pg-board > .panel").getBoundingClientRect().height`), 36);
    await mouse(`document.querySelector('.pg-board .hide-key')`);
    await settled();
    assert.equal((await run<Metrics>(METRICS)).board.h, maximum.board.h, "showing the Board restores its size");

    // The no-station address shares the saved layout and still gives the Board its divider.
    await cmd("Page.navigate", { url: `${app.base}/?open=:one.psf&nostation=1` });
    await until(
      "the flow without a station",
      `document.querySelector(".pg-flow .sum")?.textContent.startsWith("one.psf")`,
    );
    await until("Commander without a station", `document.querySelector(".win").dataset.mode === "commander"`);
    await settled();
    const guest = await run<Metrics>(METRICS);
    assert.equal(guest.size, maximum.size, "the no-station window keeps the chosen Board height");
    assert.ok(guest.flow.w > 0 && guest.board.h === guest.size, "Flow and the Board still fill the Commander split");
    assert.ok(await run<boolean>(`new URL(location.href).searchParams.has("nostation")`));
    assert.deepEqual(page.errors, []);
  } finally {
    await app.stop();
  }
});

test("Commander preserves the editing-page minimum in short stationless windows", {
  skip: missing,
  timeout: 180_000,
}, async () => {
  const tmp = tempDir("commander-resize-stationless");
  const folder = path.join(tmp, "work"),
    home = path.join(tmp, "home");
  fs.mkdirSync(home);
  fs.mkdirSync(folder);
  fs.writeFileSync(
    path.join(folder, "one.psf"),
    `${JSON.stringify({ paperboat: 1, station: { name: "solver-station" }, flow: { nodes: [], edges: [] } })}\n`,
  );
  fs.writeFileSync(path.join(home, "settings.json"), JSON.stringify({ version: 1, theme: "light", scale: 1 }));
  const app = await startApp(tmp, { folder, env: testEnv(tmp, { HOME: home }), station: false });
  const { page } = app;
  try {
    const { cmd, run, until, settled, key } = page;
    await cmd("Page.navigate", { url: `${app.base}/?open=:one.psf&nostation=1` });
    await until("the stationless flow", `document.querySelector(".pg-flow .sum")?.textContent.startsWith("one.psf")`);
    await key("m", "KeyM", 77, 1);
    await until("Commander without a station", `document.querySelector(".win").dataset.mode === "commander"`);
    await settled();

    const before = await run<Metrics>(METRICS);
    assert.equal(before.size, 330, "the stationless Board starts at its default height");
    const handle = `document.querySelector(".commander-board-split .split-handle")`;
    await drag(page, handle, 0, -80);
    await settled();
    const resized = await run<Metrics>(METRICS);
    assert.equal(resized.size, 410, "the stationless Board can grow through its shared gutter");
    assert.equal(
      resized.stored,
      resized.size,
      "the desired stationless size is saved before constraining the viewport",
    );

    await checkShortWindows(page, resized.size);
    assert.deepEqual(page.errors, []);
  } finally {
    await app.stop();
  }
});
