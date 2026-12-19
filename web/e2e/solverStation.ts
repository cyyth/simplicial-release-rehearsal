// What solver.test.ts and notch.test.ts share: the solver station and the scratchpad, opened on the Board, and the
// run notch opened and run.
import assert from "node:assert/strict";
import fs from "node:fs";
import path from "node:path";
import { BUILD, missing, type Page, sleep, startApp, tempDir, testEnv } from "./harness.ts";
import { shortcutModifier } from "./shortcuts.ts";
export const SOLVER = path.join(BUILD, "tests/paperboat_solver_station");
export const skip = missing || (!fs.existsSync(SOLVER) && "no solver station (PAPERBOAT_BUILD_TESTS)");

// The scratchpad with a toolkit installed whose Integrator is in continuous form, as the control toolkit's (tests/plugins/continuous.cpp).
export const TOOLKITS = path.join(BUILD, "tests/e2e-toolkits");
const CTRL = shortcutModifier().mask;
export const skipScratch =
  missing || (!fs.existsSync(TOOLKITS) && "no e2e toolkit (PAPERBOAT_BUILD_TESTS, shared libraries)");

/** A station (the solver station, or the scratchpad on `flow`), the page's server and a browser on it, its Board shown. */
export async function onStation(
  name: string,
  body: (page: Page, shot: (name: string) => Promise<void>) => Promise<void>,
  on: { bin?: string; flow?: object; env?: Record<string, string>; before?: string; noScope?: boolean } = {},
) {
  const tmp = tempDir(name);
  const folder = path.join(tmp, "flows");
  fs.mkdirSync(folder);
  if (on.flow)
    fs.writeFileSync(
      path.join(folder, "flow.psf"),
      JSON.stringify({ paperboat: 1, station: { name: "scratchpad" }, ...on.flow }),
    );
  const app = await startApp(tmp, { folder, env: testEnv(tmp, on.env), station: { bin: on.bin ?? SOLVER } });
  const { page } = app;
  try {
    const { cmd, until, key } = page;
    if (on.before) await cmd("Page.addScriptToEvaluateOnNewDocument", { source: on.before });
    await cmd("Page.navigate", { url: app.url(on.flow ? "flow.psf" : undefined) });
    // the station's starter (a flow of the test's own is waited for next: it may leave Run disabled)
    if (!on.flow)
      await until(
        "the station's starter",
        `document.querySelector('.notch-content .key:not([disabled])')?.textContent.includes("Run")`,
        40000,
      );
    if (on.flow)
      await until("the flow", `document.querySelector(".pg-flow .sum")?.textContent.startsWith("flow.psf")`, 40000);
    if (!on.noScope) {
      // a flow with no Scope (#289) has none on the Board to wait for
      await key("3", "Digit3", 51, 1); // Alt 3: the Board
      await until("the Scope", `document.querySelector(".pg-board .scope")`);
    }
    await body(page, app.shot);
    assert.deepEqual(page.errors, []);
  } finally {
    await app.stop();
  }
}

const SCOPE = `document.querySelector(".pg-board .scope canvas").toDataURL()`;
/** The Scope's picture once it stops changing (it redraws on the next frames). */
export async function scopePicture(page: Page) {
  let last = "",
    same = 0;
  for (let i = 0; i < 100 && same < 4; i++) {
    await sleep(100);
    const now = await page.run<string>(SCOPE);
    same = now === last ? same + 1 : 0;
    last = now;
  }
  return last;
}
/** The Scope's picture of the whole run with its labels' room measured afresh: zoomed in, then A (autoscale). The wider
 *  labels of a replay keep their room until the span changes, so without this two pictures of one run can differ by a few
 *  pixels of margin. */
export async function wholeRunPicture(page: Page) {
  const drawn = await scopePicture(page); // to the end first
  const over = await page.still(`document.querySelector(".pg-board .scope .u-over")`);
  assert.ok(over, "the Scope's plot");
  await page.cmd("Input.dispatchMouseEvent", {
    type: "mouseWheel",
    x: over[0],
    y: over[1],
    deltaX: 0,
    deltaY: -400,
    modifiers: CTRL,
  });
  assert.notEqual(await scopePicture(page), drawn, "the wheel zooms in");
  await page.run(`document.querySelector(".pg-board .scope").focus()`);
  await page.key("a", "KeyA", 65);
  await page.run(`document.activeElement?.blur()`);
  return scopePicture(page);
}
/** The run notch open with its focus in, which holds it open (Ctrl ., or focus moved into it when it is open already). */
export async function openNotch(page: Page) {
  const held = `document.querySelector(".notch[data-open]") && document.activeElement?.closest(".notch-content")`;
  for (let i = 0; i < 3 && !(await page.run<boolean>(`!!(${held})`)); i++) {
    if (await page.run<boolean>(`!!document.querySelector(".notch[data-open]")`))
      await page.run(`document.querySelector(".notch-content button:not(:disabled)")?.focus()`);
    else await page.key(".", "Period", 190, CTRL);
    await page.until("the run notch open", held, 3000).catch(() => {});
  }
  await page.until("the run notch open, its focus in", held);
  // and still: it rises, then widens, and its content slides in; a click aimed before then lands where a key was. A
  // page that slides (Alt 1, Alt 3) moves it too, after: the slide's end tells the notch to measure its room again
  // (pb:avoid, RunNotch), and its content glides there. Still while the page slides is not still: a click in the
  // few ms between the slide's end and the glide's start lands where a key was (the Replay speed's well, the
  // fidelity chip there now)
  const moving = `document.getAnimations().some((a) => a.playState === "running" && a.effect?.target?.closest?.(".notch, .pcol"))`;
  await page.until("the pages and the run notch still", `!(${moving})`, 5000);
  await page.run(`new Promise((r) => setTimeout(() => requestAnimationFrame(() => requestAnimationFrame(r)), 50))`); // pb:avoid's glide begun
  await page.until("the run notch still", `!(${moving})`, 5000);
}
/** Runs, and gives how long the run took on the wall clock, s: from Run to done. */
export async function timedRun(page: Page, ms = 60000) {
  await openNotch(page);
  await page.click(".notch-full .key", "Run");
  const start = Date.now();
  await page
    .until("the run started", `!document.querySelector('.run-state[data-status="done"]')`, 5000)
    .catch(() => {});
  await page.until("the run done", `document.querySelector('.run-state[data-status="done"]')`, ms);
  return (Date.now() - start) / 1000;
}
export const sineOn = (via: object[], edges: object[]) => ({
  flow: {
    nodes: [
      { id: "sine", type: "sine", params: { frequency: 0.5 }, pos: [0, 0] },
      ...via,
      { id: "scope", type: "scope", pos: [400, 0] },
    ],
    edges,
  },
  run: { duration: 4, dt: 0.2 },
});
