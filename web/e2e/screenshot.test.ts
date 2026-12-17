// End to end: Screenshot and annotate (the kit's) saving into the open folder. The page tells the kit what is in
// it (App.tsx, `existing`): the name Save offers is one no file has, and a typed one that is there asks before it is
// replaced (paperboat-ui#441). The tab's capture, which a headless browser hasn't got, is a canvas's.
import assert from "node:assert/strict";
import fs from "node:fs";
import path from "node:path";
import { test } from "node:test";
import { missing, shot, startApp, tempDir, testEnv } from "./harness.ts";

const CAPTURE = `navigator.mediaDevices.getDisplayMedia = async () => {
  const c = document.createElement("canvas");
  c.width = innerWidth; c.height = innerHeight;
  const g = c.getContext("2d");
  let n = 0;
  setInterval(() => { g.fillStyle = n++ % 2 ? "#456" : "#457"; g.fillRect(0, 0, c.width, c.height); }, 50);
  return c.captureStream(30);
};
delete navigator.mediaDevices.constructor.prototype.setCaptureHandleConfig;`;

test("a screenshot: Save offers a free name, and asks before it replaces a file that is there", {
  skip: missing,
  timeout: 180_000,
}, async () => {
  const tmp = tempDir("screenshot");
  const folder = path.join(tmp, "flows"),
    shots = path.join(folder, "screenshots");
  fs.mkdirSync(shots, { recursive: true });
  fs.writeFileSync(
    path.join(folder, "one.psf"),
    JSON.stringify({ paperboat: 1, station: { name: "scratchpad" }, flow: { nodes: [], edges: [] } }),
  );
  // there before the page opened: "mine", and every name the next minutes would offer
  const old = "not a picture";
  const two = (n: number) => String(n).padStart(2, "0");
  const minutes = Array.from({ length: 6 }, (_, i) => new Date(Date.now() + i * 60_000)).map(
    (d) =>
      `simplicial-${d.getFullYear()}-${two(d.getMonth() + 1)}-${two(d.getDate())}-${two(d.getHours())}${two(d.getMinutes())}`,
  );
  for (const name of ["mine", ...minutes])
    for (const theme of ["light", "dark"]) fs.writeFileSync(path.join(shots, `${name}-${theme}.webp`), old);
  const before = fs.readdirSync(shots).length;
  const app = await startApp(tmp, { folder, env: testEnv(tmp) });
  const { page } = app;
  try {
    const { cmd, run, until, key, click } = page;
    await cmd("Page.addScriptToEvaluateOnNewDocument", { source: CAPTURE });
    await cmd("Page.navigate", { url: app.url("one.psf") });
    await until("the flow", `document.querySelector(".pg-flow .sum")?.textContent.startsWith("one.psf")`, 40000);
    await click(".menubar .menu-title", "View");
    await click(".menu .menu-item", "Screenshot and annotate");
    await until("the capture's choices", `document.querySelector('[role="dialog"][aria-label="Screenshot"]')`);
    await click(".shot-ask .key", "Capture");
    const editor = `document.querySelector('[role="dialog"][aria-label="Screenshot and annotate"]')`;
    await until("the screenshot", editor);
    await page.settled();

    await key("s", "KeyS", 83, 2);
    const name = `document.querySelector("#shot-name")`;
    await until("Save", name);
    const offered = await run<string>(`${name}.value`);
    assert.ok(minutes.includes(offered.replace(/-2$/, "")) && offered.endsWith("-2"), `a free name: ${offered}`);

    // a name that is there
    const type = async (text: string) => {
      await run(`${name}.focus(), ${name}.select()`);
      await cmd("Input.insertText", { text });
    };
    const ask = `document.querySelector('[role="dialog"][aria-label="Replace mine?"], [role="alertdialog"][aria-label="Replace mine?"]')`;
    await type("mine");
    await key("Enter", "Enter", 13);
    await until("the question", ask);
    await page.settled();
    await shot(page, "screenshot-replace");
    assert.match(await run<string>(`${ask}.textContent`), /Already there: .*mine-(light|dark)\.webp/);
    assert.equal(fs.readdirSync(shots).length, before, "nothing written yet");
    assert.equal(fs.readFileSync(path.join(shots, "mine-light.webp"), "utf8"), old);
    await key("Escape", "Escape", 27); // Cancel
    await until("the question gone", `!${ask} && ${name}`);
    assert.equal(fs.readFileSync(path.join(shots, "mine-light.webp"), "utf8"), old, "Cancel leaves it");

    await key("Enter", "Enter", 13);
    await until("the question again", ask);
    await click('[aria-label="Replace mine?"] button', "Replace");
    await until("Save gone", `!${name}`);
    const now = ["light", "dark"].map((t) => fs.readFileSync(path.join(shots, `mine-${t}.webp`)).subarray(0, 4));
    assert.ok(
      now.some((b) => b.toString() === "RIFF"),
      "Replace writes the picture",
    );
    assert.deepEqual(page.errors, []);
  } finally {
    await app.stop();
  }
});
