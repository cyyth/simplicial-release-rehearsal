// End to end (#52): the bar fits a Paperboat window at its least width, 960 px of page at every interface scale (the
// Launcher widens the window with the zoom). A stand-in paperboatWindow makes it one: WindowKeys draws its keys over the
// bar's right end, on the room the bar keeps for them. No key past the edge, none under another, each one clickable.
// SIMPLICIAL_E2E_SHOTS=<folder>: a screenshot of each scale's bar there.
import assert from "node:assert/strict";
import fs from "node:fs";
import path from "node:path";
import { test } from "node:test";
import { missing, port, spawnServer, startApp, tempDir, testEnv, waitForServer } from "./harness.ts";

const WINDOW = `window.paperboatWindow = { platform: "linux", minimize() {}, toggleMaximize() {}, close() {}, setZoom() {}, onMaximized(fn) { fn(false); return () => {}; } };`;

/** Every key of the bar and the window keys: its name, its box, whether a click at its middle lands on it. */
const KEYS = `(() => {
  const keys = [...document.querySelectorAll(".bar button, .window-keys button")].filter((b) => b.getClientRects().length);
  return keys.map((b) => {
    const r = b.getBoundingClientRect(), hit = document.elementFromPoint(r.x + r.width / 2, r.y + r.height / 2);
    return { name: b.getAttribute("aria-label") || b.textContent.trim(), l: r.left, r: r.right, t: r.top, b: r.bottom, hit: !!hit && b.contains(hit) };
  });
})()`;

test("the bar fits 960 px at 75, 100 and 125 %; a wide window's keeps its well and the switch's names", {
  skip: missing,
  timeout: 180_000,
}, async () => {
  const tmp = tempDir("bar");
  const folder = path.join(tmp, "a folder with a long name for the well"),
    short = path.join(tmp, "sp"),
    home = path.join(tmp, "home");
  fs.mkdirSync(home);
  for (const f of [folder, short]) {
    fs.mkdirSync(f);
    fs.writeFileSync(
      path.join(f, "one.psf"),
      `${JSON.stringify({ paperboat: 1, station: { name: "scratchpad" }, flow: { nodes: [], edges: [] } })}\n`,
    );
  }
  const env = testEnv(tmp, { HOME: home });
  const app = await startApp(tmp, { folder, env });
  const { page, station } = app;
  // a second page server, on a folder with a short name
  const web2 = await port();
  app.kids.push(spawnServer(web2, short, env));
  try {
    await waitForServer(web2);
    const { cmd, run, until, settled, key } = page;
    await cmd("Page.addScriptToEvaluateOnNewDocument", { source: WINDOW });

    for (const scale of [0.75, 1, 1.25]) {
      // the scale is the shared setting (the page asks its server); the window zooms, so the page sees 960 px
      fs.writeFileSync(path.join(home, "settings.json"), JSON.stringify({ version: 1, theme: "light", scale }));
      await cmd("Emulation.setDeviceMetricsOverride", {
        width: 960,
        height: 640,
        deviceScaleFactor: scale,
        mobile: false,
      });
      await cmd("Page.navigate", { url: app.url("one.psf") });
      await until(
        "the flow and the window keys",
        `document.querySelector(".pg-flow .sum")?.textContent.startsWith("one.psf") && document.querySelector(".window-keys") && document.querySelector(".ws-well")`,
        40000,
      );
      await settled(); // the keys follow their room after a layout
      const at = `${scale * 100} %`;
      assert.equal(await run("innerWidth"), 960, at);
      if (process.env.SIMPLICIAL_E2E_SHOTS) {
        const shot = (await cmd("Page.captureScreenshot", {
          clip: { x: 0, y: 0, width: 960, height: 60, scale: 1 },
        })) as { result?: { data?: string } };
        fs.writeFileSync(
          path.join(process.env.SIMPLICIAL_E2E_SHOTS, `bar-${scale * 100}.png`),
          Buffer.from(shot.result!.data!, "base64"),
        );
      }
      const bar = await run<{ sw: number; cw: number; room: number }>(
        `(() => { const b = document.querySelector(".bar"); return { sw: b.scrollWidth, cw: b.clientWidth, room: document.querySelector(".window-keys-room").getBoundingClientRect().right }; })()`,
      );
      assert.ok(bar.sw <= bar.cw, `${at}: the bar's content is ${bar.sw - bar.cw} px too wide`);
      assert.ok(bar.room <= 960, `${at}: the window keys' room ends at ${bar.room}`);
      const keys = await run<{ name: string; l: number; r: number; t: number; b: number; hit: boolean }[]>(KEYS);
      for (const n of [
        "Minimize",
        "Close",
        "Panels: show or hide",
        "Console (Ctrl `)",
        "Navigator",
        "Commander",
        "Lookout",
      ])
        assert.ok(
          keys.some((k) => k.name === n),
          `${at}: no ${n} key`,
        );
      for (const k of keys) {
        assert.ok(k.l >= 0 && k.r <= 960, `${at}: ${k.name} is past the edge (${k.l}–${k.r})`);
        assert.ok(k.hit, `${at}: a click on ${k.name} lands on something else`);
        for (const o of keys)
          if (o !== k)
            assert.ok(k.r <= o.l || o.r <= k.l || k.b <= o.t || o.b <= k.t, `${at}: ${k.name} overlaps ${o.name}`);
      }
    }

    // the view switch, folded to its pictures, still steps with the keyboard
    await run(`document.querySelector('.modes [role="radio"][aria-checked="true"]').focus()`);
    await key("ArrowRight", "ArrowRight", 39);
    await until("Commander", `document.querySelector(".win").dataset.mode === "commander"`);
    await key("ArrowRight", "ArrowRight", 39);
    await until("Lookout", `document.querySelector(".win").dataset.mode === "lookout"`);

    // the well shrinks before the switch folds: at 1200 px the names fit beside a shrunk well, and come back on a resize
    await cmd("Emulation.setDeviceMetricsOverride", { width: 1200, height: 800, deviceScaleFactor: 1, mobile: false });
    await until("the switch's names", `document.querySelector(".bar").dataset.fit === "fold1"`);
    await settled();
    assert.ok(
      await run(`(() => { const b = document.querySelector(".bar"); return b.scrollWidth <= b.clientWidth; })()`),
      "at 1200 px the bar is too wide",
    );

    // a wide window with room to spare: a short name's well (its Files key and its menu) keeps the kit's 150 px, the switch keeps its names
    fs.writeFileSync(path.join(home, "settings.json"), JSON.stringify({ version: 1, theme: "light", scale: 1 }));
    await cmd("Emulation.setDeviceMetricsOverride", { width: 1440, height: 900, deviceScaleFactor: 1, mobile: false });
    await cmd("Page.navigate", { url: `http://127.0.0.1:${web2}/?station=ws://localhost:${station}&open=:one.psf` });
    await until(
      "the flow and the well",
      `document.querySelector(".pg-flow .sum")?.textContent.startsWith("one.psf") && document.querySelector(".window-keys") && document.querySelector(".ws-well")`,
      40000,
    );
    await settled();
    const wide = await run<{
      well: number;
      names: string;
      tight: boolean;
    }>(`(() => ({ well: document.querySelector(".ws-well-wrap").getBoundingClientRect().width,
      names: [...document.querySelectorAll('.modes .bar-label')].map((n) => n.getBoundingClientRect().width > 1 ? n.textContent : "").join(" "), tight: (document.querySelector(".bar").dataset.fit ?? "").includes("fold") }))()`);
    assert.ok(wide.well >= 150, `at 1440 px, sp's well is ${wide.well} px`);
    assert.deepEqual([wide.names, wide.tight], ["Navigator Commander Lookout", false]);
  } finally {
    await app.stop();
  }
});
