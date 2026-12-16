// End to end: a narrow window. The pages keep 360 px (the kit's usePanelFit): with the Variables open at 1280 px
// nothing changes; narrower, the Variables fold to their slim bar when the flow would drop under 360 px, and no
// panel covers another. Opened again they lie over the flow without squeezing it, and a click in the flow folds them
// again. Lookout's drawers fold the same way round the Board. Below 860 px the page rail is a tab bar at the bottom
// of the window, under the pages, as Malachite's (malachite#261); above it, a column at the left. Wide again, the
// layout is the one the user had. 560 px is the least width (the owner, 2026-12-08: useBarFit keeps it). SIMPLICIAL_SHOTS=<dir> saves the screenshots.
import assert from "node:assert/strict";
import fs from "node:fs";
import path from "node:path";
import { test } from "node:test";
import { missing, startApp, tempDir, testEnv } from "./harness.ts";

const MAIN = 360; // the pages' minimum (App.tsx PAGES_MIN)
type Box = { name: string; cls: string; x: number; y: number; w: number; h: number };
const BOX = (
  sel: string,
) => `(() => { const e = document.querySelector(${JSON.stringify(sel)}); if (!e || !e.getClientRects().length) return null; const r = e.getBoundingClientRect();
  return { name: e.getAttribute("aria-label") ?? e.className, cls: e.className, x: r.x, y: r.y, w: r.width, h: r.height }; })()`;
const ALT = 1,
  CTRL = 2,
  SHIFT = 8;
/** Cards side by side that overlap: one starts before the one to its right ends. */
const overlaps = (row: (Box | null)[]) => {
  const bs = row.filter((b): b is Box => !!b && b.w > 0 && b.h > 0);
  return bs.flatMap((a) =>
    bs
      .filter((b) => a !== b && a.x < b.x && a.x + a.w > b.x + 0.5 && a.y < b.y + b.h && b.y < a.y + a.h)
      .map((b) => `${a.name} over ${b.name}`),
  );
};

test("a narrow window: the flow keeps its width, and the page rail goes under the pages below 860 px", {
  skip: missing,
  timeout: 240_000,
}, async () => {
  const tmp = tempDir("narrow");
  const folder = path.join(tmp, "work"),
    home = path.join(tmp, "home");
  fs.mkdirSync(home);
  fs.mkdirSync(folder);
  fs.writeFileSync(
    path.join(folder, "one.psf"),
    `${JSON.stringify({ paperboat: 1, station: { name: "scratchpad" }, flow: { nodes: [], edges: [] } })}\n`,
  );
  fs.writeFileSync(path.join(home, "settings.json"), JSON.stringify({ version: 1, theme: "light", scale: 1 }));
  const env = testEnv(tmp, { HOME: home });
  const app = await startApp(tmp, { folder, env });
  const { page } = app;
  try {
    const { run, until, settled, key, mouse, cmd } = page;
    await cmd("Page.navigate", { url: app.url("one.psf") });
    await until(
      "the flow",
      `document.querySelector(".pg-flow .sum")?.textContent.startsWith("one.psf") && document.querySelector(".react-flow__pane")`,
      40000,
    );
    await run(`document.querySelectorAll(".toast").forEach((t) => t.remove())`); // Opened one.psf: not in the screenshots
    const box = (sel: string) => run<Box | null>(BOX(sel));
    const size = async (width: number) => {
      await cmd("Emulation.setDeviceMetricsOverride", { width, height: 800, deviceScaleFactor: 1, mobile: false });
      await settled(); // the page lays itself out at the new width
    };
    const shot = async (name: string) => {
      const dir = process.env.SIMPLICIAL_SHOTS;
      if (!dir) return;
      fs.mkdirSync(dir, { recursive: true });
      await run(`document.querySelectorAll(".toast").forEach((t) => t.remove())`);
      const r = (await cmd("Page.captureScreenshot", { format: "png" })) as { result?: { data?: string } };
      fs.writeFileSync(path.join(dir, `simplicial-${name}.png`), Buffer.from(r.result!.data!, "base64"));
    };
    const slim = (b: Box | null) => !!b && b.w <= 40;
    const away = (b: Box | null) => !b || b.w <= 40; // a slim bar, or not there (the scratchpad shows no Station page)
    const rail = async (width: number, what: string) => {
      const r = (await box(".page-rail"))!,
        bay = (await box(".pages.bay"))!,
        win = (await box(".win"))!;
      if (width > 860) {
        assert.ok(r.h > r.w && r.x < bay.x, `${what} at ${width}: the page rail a column at the left`);
        return;
      }
      assert.ok(
        r.w > r.h && r.w >= win.w - 2 * 14 - 1 - 52,
        `${what} at ${width}: the page rail a bar across the window (${r.w}×${r.h})`,
      );
      assert.ok(r.y >= bay.y + bay.h - 1 && r.y + r.h <= win.y + win.h + 1, `${what} at ${width}: under the pages`);
      assert.ok(
        bay.x <= 14 + 1,
        `${what} at ${width}: the pages start at the window's left (x ${bay.x}), no blank column`,
      );
    };

    // The empty canvas's hint is one line in the canvas's middle (#603: its key stood far above its words).
    const hint = (width: number) =>
      run<{ key: number; words: number; lines: number; dx: number; dy: number }>(`(() => {
        const p = document.querySelector(".pg-flow .canvas-empty"), words = document.createRange(), all = document.createRange();
        words.selectNode([...p.childNodes].find((n) => n.nodeType === 3 && n.data.includes("double-click")));
        all.selectNodeContents(p);
        const mid = (r) => [r.x + r.width / 2, r.y + r.height / 2];
        const [w, a, c, k] = [words, all, document.querySelector(".pg-flow .flow-canvas"), p.querySelector(".kbd")].map((e) => e.getBoundingClientRect());
        return { key: mid(k)[1], words: mid(w)[1], lines: words.getClientRects().length, dx: mid(a)[0] - mid(c)[0], dy: mid(a)[1] - mid(c)[1] };
      })()`).then((h) => {
        assert.ok(
          Math.abs(h.key - h.words) <= 3 && h.lines === 1,
          `at ${width} the hint is one line (${JSON.stringify(h)})`,
        );
        assert.ok(Math.abs(h.dx) <= 4 && Math.abs(h.dy) <= 2, `at ${width} it is in the middle (${JSON.stringify(h)})`);
      });

    // Navigator, the Variables open
    for (const width of [1280, 879, 720, 560]) {
      await size(width);
      await shot(`open-${width}`);
      const flow = await box(".pg-flow > .panel"),
        vars = await box('.main > .panel[aria-label="Variables"]'),
        bay = await box(".pages.bay");
      if (width === 1280) assert.ok(!slim(vars), "at 1280 the Variables docked as before");
      assert.ok(
        flow!.w >= MAIN - 0.5 || slim(vars),
        `at ${width} the flow keeps ${MAIN} px or the Variables are a slim bar (flow ${flow!.w}, Variables ${vars!.w})`,
      );
      assert.deepEqual(overlaps([bay, vars, await box(".page-rail")]), [], `at ${width} no panel covers another`);
      assert.ok(vars!.x + vars!.w <= width + 0.5, `at ${width} the Variables end inside the window`);
      await rail(width, "Navigator");
      await hint(width);
    }

    // 560: the Variables opened again lie over the flow, which keeps its width; a click in the flow folds them
    const before = (await box(".pg-flow > .panel"))!;
    assert.ok(slim(await box('.main > .panel[aria-label="Variables"]')), "at 560 the Variables folded");
    await mouse(`document.querySelector('.main > .panel[aria-label="Variables"] .panel-slim')`);
    await settled();
    const over = (await box('.main > .panel[aria-label="Variables"] > .panel-inner'))!;
    assert.ok(
      over.w >= 300 && over.x < before.x + before.w,
      `the Variables lie over the flow (${JSON.stringify(over)})`,
    );
    assert.equal((await box(".pg-flow > .panel"))!.w, before.w, "the flow isn't squeezed");
    await shot("overlay-560");
    await mouse(`document.querySelector(".pg-flow .panel-head > b")`); // the flow's name, beside the card
    await settled();
    assert.equal(
      await run<number>(`document.querySelectorAll(".panel.overlay").length`),
      0,
      "a click in the flow folds them again",
    );
    // Esc folds them too, the flow's canvas on screen (its keys took every Esc: QA K2), and the next Esc is the canvas's
    await mouse(`document.querySelector('.main > .panel[aria-label="Variables"] .panel-slim')`);
    await settled();
    assert.equal(
      await run<number>(`document.querySelectorAll(".panel.overlay").length`),
      1,
      "the Variables over the flow again",
    );
    await key("Escape", "Escape", 27);
    await settled();
    await shot("overlay-esc-560");
    assert.equal(
      await run<number>(`document.querySelectorAll(".panel.overlay").length`),
      0,
      "Esc folds them, the canvas on screen",
    );

    // focus mode at 560: the rail stays, a bar at the bottom
    await mouse(`document.querySelector(".react-flow__pane")`);
    await key("F", "KeyF", 70, CTRL | SHIFT);
    await settled();
    await shot("focus-560");
    await rail(560, "focus mode");
    await key("F", "KeyF", 70, CTRL | SHIFT);
    await settled();

    // Lookout (Alt M twice): its drawers (the Flow, opened here, and the Variables) fold round the Board, which keeps its width; the rail steps aside
    await key("m", "KeyM", 77, ALT);
    await key("m", "KeyM", 77, ALT);
    await until("Lookout", `document.querySelector(".win").dataset.mode === "lookout"`);
    await size(1280);
    for (const name of ["Flow", "Variables"]) {
      await mouse(`document.querySelector('.panel[aria-label="${name}"] .panel-slim')`);
      await settled();
    }
    for (const width of [1280, 879, 720, 560]) {
      await size(width);
      await shot(`lookout-${width}`);
      const st = await box(".pg-station > .panel"),
        board = await box(".pg-board > .panel"),
        fl = await box(".pg-flow > .panel"),
        vars = await box('.main > .panel[aria-label="Variables"]');
      if (width === 1280)
        assert.ok(
          !slim(fl) && !slim(vars),
          `Lookout at 1280: the Flow and the Variables docked (${JSON.stringify({ fl, vars })})`,
        );
      assert.ok(
        board!.w >= MAIN - 0.5 || (away(st) && away(fl) && away(vars)),
        `Lookout at ${width}: the Board keeps ${MAIN} px or every drawer is a slim bar (${JSON.stringify({ st, board, fl, vars })})`,
      );
      assert.deepEqual(overlaps([st, board, fl]), [], `Lookout at ${width}: no drawer covers the Board`);
      assert.deepEqual(
        overlaps([await box(".pages.bay"), vars]),
        [],
        `Lookout at ${width}: the Variables beside the bay`,
      );
    }
    // 560: the Flow drawer (not at the window's edge: the Variables' slim bar is to its right) opened over the Board
    // stays inside the window and leaves some of the Board showing (QA K1: it started 25 px left of the window)
    await mouse(`document.querySelector('.panel[aria-label="Flow"] .panel-slim')`);
    await settled();
    const drawer = (await box('.panel[aria-label="Flow"] > .panel-inner'))!,
      board = (await box(".pg-board > .panel"))!;
    await shot("lookout-flow-560");
    assert.equal(
      await run<number>(`document.querySelectorAll(".panel.overlay").length`),
      1,
      "Lookout at 560: the Flow over the Board",
    );
    assert.ok(drawer.x >= 0, `Lookout at 560: the Flow's card inside the window (${JSON.stringify(drawer)})`);
    assert.ok(
      drawer.x >= board.x + 40,
      `Lookout at 560: some of the Board still shows (${JSON.stringify({ drawer, board })})`,
    );
    await key("Escape", "Escape", 27);
    await settled();
    assert.equal(
      await run<number>(`document.querySelectorAll(".panel.overlay").length`),
      0,
      "Lookout at 560: Esc folds the Flow",
    );
    await key("m", "KeyM", 77, ALT);
    await until("Navigator", `document.querySelector(".win").dataset.mode === "navigator"`);

    // wide again: the Variables docked, as the user left them
    await size(1280);
    assert.ok(!slim(await box('.main > .panel[aria-label="Variables"]')), "wide again, the Variables docked");
    assert.deepEqual(page.errors, []);
  } finally {
    await app.stop();
  }
});
