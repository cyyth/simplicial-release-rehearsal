// End to end: a run on the solver station (engine/tests/solver-station: a spring that is a Model, on a Scope, on RK45).
// The solver reaches the trace: a loose relative tolerance and a tight one draw different traces, the same one twice
// the same trace. A run goes as fast as it can, then replays on the timeline: scrubbing moves the Scope; paced at 2×,
// a run takes half its sim time. On the scratchpad: Run settings disables what changes nothing (no block there follows the
// solver), a Sine into a Scope follows the solver's steps (#126), and with a continuous Integrator installed, max step and
// sub-steps change the trace. The Scope's time axis follows the run, a window of it slides along a paced run and a replay's
// playhead, and a finished run fits whole (#206).
// SIMPLICIAL_E2E_SHOTS=<folder> keeps a screenshot of each step.
import assert from "node:assert/strict";
import { test } from "node:test";
import { choose, missing, type Page, sleep, STATION } from "./harness.ts";
import {
  onStation,
  openNotch,
  scopePicture,
  sineOn,
  skip,
  skipScratch,
  TOOLKITS,
  timedRun,
  wholeRunPicture,
} from "./solverStation.ts";

test("changing rtol changes the plotted trace", { skip, timeout: 180_000 }, () =>
  onStation("solver", async (page, shot) => {
    const { cmd, run, until, click, key } = page;
    const rtol = `document.querySelector('input[aria-label="Relative tolerance"]')`;
    /** Sets the relative tolerance in Run settings, runs, and gives the Scope's picture once it has drawn the run. */
    const runAt = async (value: string) => {
      await click(".menubar .menu-title", "Run");
      await click(".menu .menu-item", "Run settings");
      await until("Run settings", rtol);
      assert.equal(
        await run<string>(`document.querySelector('button.select[aria-label="Solver"]').dataset.value`),
        "rk45",
      );
      await run(`${rtol}.select()`);
      await cmd("Input.insertText", { text: value });
      await key("Tab", "Tab", 9);
      await key("Escape", "Escape", 27);
      await until("Run settings closed", `!${rtol}`);
      await timedRun(page);
      const picture = await scopePicture(page);
      await shot(`rtol-${value}`);
      return picture;
    };
    const loose = await runAt("0.01");
    const tight = await runAt("1e-9");
    assert.notEqual(loose, tight, "a tight tolerance draws another trace than a loose one");
    assert.equal(await runAt("0.01"), loose, "the same tolerance draws the same trace");
  }),
);

test(
  "a run goes as fast as it can, then replays and scrubs; paced at 2× it takes half its sim time",
  { skip, timeout: 180_000 },
  () =>
    onStation("replay", async (page, shot) => {
      const { run, until, cmd } = page;
      // as fast as it can, the default: 20 s of sim time in a fraction of it
      assert.equal(
        await run<string>(`document.querySelector('.notch-full button.select[aria-label="Speed"]').dataset.value`),
        "0",
      );
      const fast = await timedRun(page);
      assert.ok(fast < 5, `20 s of sim time ran in ${fast} s`);
      const end = await wholeRunPicture(page);
      await until("the replay's line", `document.querySelector('.notch-full [role=slider]')`);
      await openNotch(page);
      const now = () =>
        run<number>(`Number(document.querySelector('.notch-full [role=slider]').getAttribute("aria-valuenow"))`);
      assert.equal(await now(), 20, "it stands at the run's end");

      const seek = async (fraction: number) => {
        const p = await page.still(`document.querySelector('.notch-full [role=slider]')`, fraction);
        assert.ok(p, "the replay line");
        for (const type of ["mousePressed", "mouseReleased"])
          await cmd("Input.dispatchMouseEvent", { type, x: p[0], y: p[1], button: "left", clickCount: 1 });
      };
      // scrub: a quarter of the way along the line is 5 s, and the Scope draws the run up to there
      await seek(0.25);
      await until(
        "the playhead at 5 s",
        `Math.abs(Number(document.querySelector('.notch-full [role=slider]').getAttribute("aria-valuenow")) - 5) < 0.3`,
      );
      const scrubbed = await scopePicture(page);
      assert.notEqual(scrubbed, end, "the Scope follows the playhead");
      await shot("replay-scrubbed");

      // to the very start and back (#594): the Scope has one sample there, a dot on a second of axis, and draws as
      // usual after it. It stayed blank once the replay had been at 0, which the 10× loop below reaches by itself.
      await page.key("Home", "Home", 36); // the line has the focus from the click
      await until(
        "the playhead at 0",
        `document.querySelector('.notch-full [role=slider]').getAttribute("aria-valuenow") === "0"`,
      );
      assert.notEqual(await scopePicture(page), scrubbed, "the Scope follows the playhead to the start");
      assert.equal(
        await run<string>(`document.querySelector(".pg-board .scope .pb-results").dataset.span`),
        "0 1",
        "a second of time axis at the start",
      );
      await shot("replay-at-0");
      await openNotch(page);
      await seek(0.25);
      await until(
        "the playhead back at 5 s from the start",
        `Math.abs(Number(document.querySelector('.notch-full [role=slider]').getAttribute("aria-valuenow")) - 5) < 0.3`,
      );
      assert.equal(await scopePicture(page), scrubbed, "5 s draws as it did before the start");

      // the Station follows the playhead too, even after a run at max: x = cos 5 at 5 s, cos 15 at 15 s
      await page.key("1", "Digit1", 49, 1); // Alt 1: the Station
      await until("the Station's view", `document.querySelector(".pg-station canvas")`);
      const station = async () => {
        await sleep(600); // a frame or two of the 3D view
        const box = await run<{ x: number; y: number; width: number; height: number }>(
          `(() => { const b = document.querySelector(".pg-station canvas").getBoundingClientRect(); return { x: b.x, y: b.y, width: b.width, height: b.height }; })()`,
        );
        const { result } = (await cmd("Page.captureScreenshot", { format: "png", clip: { ...box, scale: 1 } })) as {
          result?: { data?: string };
        };
        return result?.data ?? "";
      };
      const at5 = await station();
      await shot("replay-station-5s");
      await seek(0.75);
      await until(
        "the playhead at 15 s",
        `Math.abs(Number(document.querySelector('.notch-full [role=slider]').getAttribute("aria-valuenow")) - 15) < 0.3`,
      );
      const at15 = await station();
      await shot("replay-station-15s");
      assert.notEqual(at15, at5, "the Station follows the playhead");
      await seek(0.25); // back to 5 s for what follows (the 3D view isn't pixel-for-pixel the same twice)
      await until(
        "the playhead back at 5 s",
        `Math.abs(Number(document.querySelector('.notch-full [role=slider]').getAttribute("aria-valuenow")) - 5) < 0.3`,
      );
      await page.key("3", "Digit3", 51, 1); // back to the Board
      await until("the Scope", `document.querySelector(".pg-board .scope")`);

      // loop on, then play at 10×: the playhead moves on, and goes round past the end (loop first: at
      // 10× a slow machine reaches the end, and stops there, before a click after Play lands)
      await openNotch(page);
      await choose(page, "Replay speed", "10×");
      await page.mouse(`document.querySelector('.run-more .key')`); // ⋯: loop is there
      await page.mouse(`document.querySelector('.run-more-pop .run-loop')`); // loop
      await until("loop on", `document.querySelector('.run-more-pop .run-loop[aria-pressed="true"]')`);
      await page.mouse(`document.querySelector('.run-more .key')`); // ⋯ closes
      await page.click('.notch-full .key[aria-label="Replay the run"]'); // Play
      await until(
        "the playhead moving",
        `Number(document.querySelector('.notch-full [role=slider]').getAttribute("aria-valuenow")) > 8`,
        5000,
      );
      await until(
        "round the loop",
        `Number(document.querySelector('.notch-full [role=slider]').getAttribute("aria-valuenow")) < 5`,
        8000,
      );
      await shot("replay-playing");
      await page.click('.notch-full .key[aria-label="Pause the replay"]'); // pause
      assert.equal(
        await run<boolean>(
          `[...document.querySelectorAll(".notch-full .key")].some((k) => k.textContent.trim() === "Done")`,
        ),
        false,
        "no Done key",
      );
      await run(`document.activeElement?.blur()`);
      await page.key("Escape", "Escape", 27); // the first Esc closes the open notch (simplicial#211) ...
      await until("the notch closed", `!document.querySelector(".notch[data-open]")`);
      await page.key("Escape", "Escape", 27); // ... then, with it closed, Esc leaves the replay
      await until(
        "back to the run's end",
        `Number(document.querySelector('.notch-full [role=slider]').getAttribute("aria-valuenow")) === 20`,
      );
      assert.equal(await wholeRunPicture(page), end, "the run's end draws as it did before the replay");
      assert.equal(
        await run<string>(`document.querySelector('.notch-full [aria-label="Replay speed"]').dataset.value`),
        "10",
        "the replay speed stays the one picked (#232)",
      );

      // the speed sits 16 px (--space-4) from the line, and takes one of the user's own: Custom… (0.1× to 100×)
      await openNotch(page);
      assert.equal(
        await run<number>(
          `document.querySelector('.notch-full .run-speed .select-wrap').getBoundingClientRect().left - document.querySelector('.notch-full [role=slider]').getBoundingClientRect().right`,
        ),
        16,
      );
      const well = `document.querySelector('.notch-full button.select[aria-label="Replay speed"]')`;
      await page.mouse(well);
      await until("the speed menu", `document.querySelector(".select-menu")`);
      await page.mouse(
        `[...document.querySelectorAll(".select-menu .menu-item")].find((i) => i.textContent.trim() === "Custom…")`,
      );
      await until("the custom field, focused", `document.activeElement?.matches(".select-custom input")`);
      await cmd("Input.insertText", { text: "7.5" }); // its value is selected: typing replaces it
      await page.key("Enter", "Enter", 13);
      await until("the custom speed set", `${well}.dataset.value === "7.5" && ${well}.textContent.trim() === "7.5×"`);
      await shot("replay-custom-speed");

      // realtime ×2: a 4 s run takes about 2 s
      await openNotch(page);
      await page.mouse(`document.querySelector('.run-more .key')`); // ⋯: the run's length is there
      await run(`document.querySelector('.run-more-pop input[aria-label^="Run length"]').select()`);
      await cmd("Input.insertText", { text: "4" });
      await page.key("Enter", "Enter", 13);
      await choose(page, "Speed", "2×", `document.querySelector(".run-more-pop")`); // the replay's speed is the player's own: the run's is here
      await page.mouse(`document.querySelector('.run-more .key')`); // ⋯ closes
      const paced = await timedRun(page);
      assert.ok(paced > 1.6 && paced < 3.2, `4 s of sim time at 2× ran in ${paced} s`);
      await shot("paced-2x");
    }),
);

test(
  "a flow with no Scope replays: the Station's moves are the timeline, and the Station follows the playhead (#289)",
  { skip, timeout: 180_000 },
  () =>
    onStation(
      "replay-no-scope",
      async (page, shot) => {
        const { run, until, cmd } = page;
        const now = () =>
          run<number>(`Number(document.querySelector('.notch-full [role=slider]').getAttribute("aria-valuenow"))`);
        assert.equal(await run<boolean>(`!!document.querySelector(".pg-board .scope")`), false, "nothing plots");
        await timedRun(page);
        // ▶ and the line, over the run's whole 20 s, though no monitor sampled anything
        await until("the replay's line", `document.querySelector('.notch-full [role=slider]')`);
        await openNotch(page);
        assert.equal(
          await run<string>(`document.querySelector('.notch-full [role=slider]').getAttribute("aria-valuemax")`),
          "20",
        );
        assert.ok(
          await run<boolean>(`!!document.querySelector('.notch-full .key[aria-label="Replay the run"]')`),
          "▶ Replay the run",
        );
        await shot("no-scope-replay");

        // a quarter of the way along is 5 s; at 15 s the Station is elsewhere (x = cos t)
        await page.key("1", "Digit1", 49, 1); // Alt 1: the Station
        await until("the Station's view", `document.querySelector(".pg-station canvas")`);
        const station = async () => {
          await sleep(600); // a frame or two of the 3D view
          const box = await run<{ x: number; y: number; width: number; height: number }>(
            `(() => { const b = document.querySelector(".pg-station canvas").getBoundingClientRect(); return { x: b.x, y: b.y, width: b.width, height: b.height }; })()`,
          );
          const { result } = (await cmd("Page.captureScreenshot", { format: "png", clip: { ...box, scale: 1 } })) as {
            result?: { data?: string };
          };
          return result?.data ?? "";
        };
        await seek(page, 0.25);
        await until(
          "the playhead at 5 s",
          `Math.abs(Number(document.querySelector('.notch-full [role=slider]').getAttribute("aria-valuenow")) - 5) < 0.3`,
        );
        const at5 = await station();
        await seek(page, 0.75);
        await until(
          "the playhead at 15 s",
          `Math.abs(Number(document.querySelector('.notch-full [role=slider]').getAttribute("aria-valuenow")) - 15) < 0.3`,
        );
        const at15 = await station();
        assert.notEqual(at15, at5, "the Station follows the playhead");
        await shot("no-scope-station-15s");

        // → steps by the Station's own frames (no samples to step by)
        const before = await now();
        await run(`document.querySelector('.notch-full [role=slider]').focus()`);
        await page.key("ArrowRight", "ArrowRight", 39);
        await until(
          "a step on",
          `Number(document.querySelector('.notch-full [role=slider]').getAttribute("aria-valuenow")) > ${before}`,
          5000,
        );
        const step = (await now()) - before;
        assert.ok(step > 0 && step < 2, `→ stepped ${step} s`);

        // Play moves the playhead on
        await page.click('.notch-full .key[aria-label="Replay the run"]');
        await until(
          "the playhead moving",
          `Number(document.querySelector('.notch-full [role=slider]').getAttribute("aria-valuenow")) > ${before + step + 0.2}`,
          8000,
        );
        await page.click('.notch-full .key[aria-label="Pause the replay"]');
      },
      {
        flow: {
          station: { name: "solver-station" },
          flow: { nodes: [{ id: "spring-1", type: "spring", pos: [0, 0] }], edges: [] },
          run: { duration: 20 },
        },
        noScope: true,
      },
    ),
);

// No WebGL (#102: no GPU, a VM, remote desktop): canvases get no WebGL context, as Chromium's when it can't start one.
const NO_WEBGL = `{ const get = HTMLCanvasElement.prototype.getContext;
  HTMLCanvasElement.prototype.getContext = function (kind, ...rest) { return /webgl/.test(kind) ? null : get.call(this, kind, ...rest); }; }`;

test("without WebGL only the 3D view says so: the Board's Scope draws a run", { skip, timeout: 180_000 }, () =>
  onStation(
    "no-webgl",
    async (page, shot) => {
      const { run, until } = page;
      await timedRun(page);
      await until("the Scope's trace", `document.querySelector(".pg-board .scope canvas")`);
      await scopePicture(page);
      await page.key("1", "Digit1", 49, 1); // Alt 1: the Station
      await until(
        "the 3D view's message",
        `document.querySelector(".pg-station [role=status]")?.textContent.includes("3D view unavailable: WebGL could not start")`,
      );
      assert.equal(await run<boolean>(`!!document.querySelector(".pg-station canvas")`), false);
      await page.settled(); // the page slides in
      await shot("no-webgl-station");
    },
    { before: NO_WEBGL },
  ),
);

/** Opens Run settings, does `set` there, closes it, runs, and gives the Scope's picture once it has drawn the run. */
async function runWith(page: Page, set: () => Promise<void>) {
  await page.click(".menubar .menu-title", "Run");
  await page.click(".menu .menu-item", "Run settings");
  await page.until("Run settings", `document.querySelector(".run-settings")`);
  await set();
  await page.key("Escape", "Escape", 27);
  await page.until("Run settings closed", `!document.querySelector(".run-settings")`);
  await timedRun(page);
  return scopePicture(page);
}
/** Sets a Run settings number field as a person types it. */
const typeIn = async (page: Page, label: string, value: string) => {
  await page.run(`document.querySelector('.run-settings input[aria-label="${label}"]').select()`);
  await page.cmd("Input.insertText", { text: value });
  await page.key("Tab", "Tab", 9);
};
test(
  "the scratchpad: max step and sub-steps change the trace of a block that follows the solver",
  { skip: skipScratch, timeout: 240_000 },
  () =>
    onStation(
      "scratch-solver",
      async (page, shot) => {
        const at = async (solver: string, label: string, value: string) => {
          const picture = await runWith(page, async () => {
            await choose(page, "Solver", solver, `document.querySelector(".run-settings")`);
            await page.until(label, `document.querySelector('.run-settings input[aria-label="${label}"]')`);
            await typeIn(page, label, value);
          });
          await shot(`scratch-${solver}-${label}-${value}`);
          return picture;
        };
        const coarse = await at("RK45", "Max step", "1"),
          fine = await at("RK45", "Max step", "0.05");
        assert.notEqual(coarse, fine, "a smaller max step draws another trace");
        const one = await at("Euler", "Sub-steps", "1"),
          many = await at("Euler", "Sub-steps", "20");
        assert.notEqual(one, many, "more sub-steps draw another trace");
        // nothing there is disabled: the run had something to integrate
        await runWith(page, async () =>
          assert.equal(await page.run<boolean>(`!!document.querySelector(".run-settings .solver-unused")`), false),
        );
      },
      {
        bin: STATION,
        env: { PAPERBOAT_TOOLKIT_PATH: TOOLKITS },
        flow: sineOn(
          [{ id: "int", type: "integrator", pos: [200, 0] }],
          [
            { from: ["sine", "y"], to: ["int", "u"] },
            { from: ["int", "y"], to: ["scope", "a"] },
          ],
        ),
      },
    ),
);

test(
  "the scratchpad: a Sine into a Scope follows the solver, so max step changes its trace (#126)",
  { skip: missing, timeout: 240_000 },
  () =>
    onStation(
      "scratch-sine",
      async (page, shot) => {
        const at = async (label: string, value: string) => {
          const picture = await runWith(page, async () => {
            await choose(page, "Solver", "RK45", `document.querySelector(".run-settings")`);
            await page.until(label, `document.querySelector('.run-settings input[aria-label="${label}"]')`);
            assert.equal(
              await page.run<boolean>(`!!document.querySelector(".run-settings .solver-unused")`),
              false,
              "the solver isn't disabled: the Sine follows it",
            );
            await typeIn(page, label, value);
          });
          await shot(`scratch-sine-${label}-${value}`);
          return picture;
        };
        const coarse = await at("Max step", "1"),
          fine = await at("Max step", "0.05");
        assert.notEqual(coarse, fine, "a smaller max step draws the Sine more finely");
        assert.equal(await at("Max step", "1"), coarse, "the same max step draws the same trace");
        // View › Sample times: the Sine outlined as continuous on the Flow, and a legend
        await page.key("2", "Digit2", 50, 1); // Alt 2: the Flow
        await page.until("the Flow", `document.querySelector('.react-flow__node[data-id="sine"]')`);
        await page.click(".menubar .menu-title", "View");
        await page.click(".menu .menu-item", "Sample times");
        await page.until("the legend", `document.querySelector(".sample-legend")?.textContent.includes("Continuous")`);
        assert.notEqual(
          await page.run<string>(
            `getComputedStyle(document.querySelector('.react-flow__node[data-id="sine"] > :first-child')).outlineStyle`,
          ),
          "none",
        );
        await page.settled(); // the page slides in
        await shot("scratch-sine-sample-times");
      },
      { bin: STATION, flow: sineOn([], [{ from: ["sine", "y"], to: ["scope", "a"] }]) },
    ),
);

test(
  "the scratchpad: Refine draws a Sine at RK45's max step more finely, and Output step at its multiples (#126)",
  { skip: missing, timeout: 240_000 },
  () =>
    onStation(
      "scratch-refine",
      async (page, shot) => {
        const at = async (label: string, value: string) => {
          const picture = await runWith(page, async () => {
            await choose(page, "Solver", "RK45", `document.querySelector(".run-settings")`);
            await page.until(label, `document.querySelector('.run-settings input[aria-label="${label}"]')`);
            await typeIn(page, label, value);
          });
          await shot(`scratch-refine-${label}-${value}`);
          return picture;
        };
        const one = await at("Refine", "1"),
          four = await at("Refine", "4");
        assert.notEqual(one, four, "Refine 4 draws the Sine inside each step");
        assert.notEqual(await at("Output step, s", "0.5"), four, "an output step of 0.5 s draws it coarser again");
      },
      { bin: STATION, flow: sineOn([], [{ from: ["sine", "y"], to: ["scope", "a"] }]) },
    ),
);

/** The Scope's time axis, [from, to] s: where its A/B cursors land (a third and two thirds along it). */
async function xRange(page: Page): Promise<[number, number]> {
  const ab = `[...document.querySelectorAll(".pg-board .scope .pb-plot2d-btn")].find((b) => b.textContent.trim() === "A/B")`;
  await page.mouse(ab);
  await page.until("the cursors' readout", `document.querySelector(".pg-board .scope-readout")`);
  const [c1, c2] = await page.run<number[]>(
    `[...document.querySelectorAll(".pg-board .scope-readout span")].slice(0, 2).map((s) => parseFloat(s.textContent.split(" ")[1]))`,
  );
  await page.mouse(ab); // off again
  return [2 * c1 - c2, 2 * c2 - c1];
}
/** Clicks the run's line in the notch `fraction` along it: a replay's playhead there. */
async function seek(page: Page, fraction: number) {
  await openNotch(page);
  const at = await page.run<[number, number]>(
    `(() => { const b = document.querySelector('.notch-full [role=slider]').getBoundingClientRect(); return [b.x + b.width * ${fraction}, b.y + b.height / 2]; })()`,
  );
  for (const type of ["mousePressed", "mouseReleased"])
    await page.cmd("Input.dispatchMouseEvent", { type, x: at[0], y: at[1], button: "left", clickCount: 1 });
}
const playhead = (page: Page) =>
  page.run<number>(`Number(document.querySelector('.notch-full [role=slider]').getAttribute("aria-valuenow"))`);
/** Does `set` in the run notch's ⋯ (the run's length and speed are there), then closes it. */
async function inMore(page: Page, set: () => Promise<unknown>) {
  await openNotch(page);
  await page.mouse(`document.querySelector('.run-more .key')`);
  await page.until("the notch's ⋯", `document.querySelector(".run-more-pop")`);
  await set();
  await page.mouse(`document.querySelector('.run-more .key')`);
}
/** Types a run length into the run notch. */
const length = (page: Page, s: string) =>
  inMore(page, async () => {
    await page.run(`document.querySelector('.run-more-pop input[aria-label^="Run length"]').select()`);
    await page.cmd("Input.insertText", { text: s });
    await page.key("Enter", "Enter", 13);
  });
/** Leaves a replay: the first Esc closes the open notch, the next leaves the replay. */
async function leaveReplay(page: Page) {
  await page.run(`document.activeElement?.blur()`);
  await page.key("Escape", "Escape", 27);
  await page.until("the notch closed", `!document.querySelector(".notch[data-open]")`);
  await page.key("Escape", "Escape", 27);
}
const near = ([a, b]: [number, number], [x, y]: [number, number], what: string) =>
  assert.ok(
    Math.abs(a - x) < 0.2 && Math.abs(b - y) < 0.3,
    `${what}: the Scope shows ${a.toFixed(2)}…${b.toFixed(2)} s, not ${x}…${y} s`,
  );

test(
  "the scratchpad: the Scope's time axis follows the run, at any length, Refine and Output step, and in replay",
  { skip: missing, timeout: 240_000 },
  () =>
    onStation(
      "scratch-follow",
      async (page, shot) => {
        await timedRun(page);
        await scopePicture(page);
        near(await xRange(page), [0, 4], "a 4 s run");
        await length(page, "20");
        await timedRun(page);
        await scopePicture(page);
        await shot("follow-20s");
        near(await xRange(page), [0, 20], "then a 20 s run");
        await runWith(page, () => typeIn(page, "Refine", "4"));
        near(await xRange(page), [0, 20], "a 20 s run at Refine 4");
        await runWith(page, () => typeIn(page, "Output step, s", "0.5"));
        near(await xRange(page), [0, 20], "a 20 s run at an output step of 0.5 s");
        await length(page, "7");
        await timedRun(page);
        await scopePicture(page);
        near(await xRange(page), [0, 7], "a shorter run after it");
        // replay: scrubbed to a quarter, the Scope shows the run up to the playhead
        await seek(page, 0.25);
        await page.until(
          "the playhead near 1.75 s",
          `Math.abs(Number(document.querySelector('.notch-full [role=slider]').getAttribute("aria-valuenow")) - 1.75) < 0.3`,
        );
        await scopePicture(page);
        near(await xRange(page), [0, await playhead(page)], "scrubbed in replay");
        await shot("follow-replay");
        await leaveReplay(page);
        // a pan on the result freezes it; the next run follows again
        const over = await page.run<[number, number]>(
          `(() => { const b = document.querySelector(".pg-board .scope .u-over").getBoundingClientRect(); return [b.x + b.width / 2, b.y + b.height / 2]; })()`,
        );
        await page.cmd("Input.dispatchMouseEvent", { type: "mouseMoved", x: over[0], y: over[1] });
        await page.cmd("Input.dispatchMouseEvent", {
          type: "mousePressed",
          x: over[0],
          y: over[1],
          button: "left",
          clickCount: 1,
        });
        await page.cmd("Input.dispatchMouseEvent", {
          type: "mouseMoved",
          x: over[0] + 80,
          y: over[1],
          button: "left",
          buttons: 1,
        });
        await page.cmd("Input.dispatchMouseEvent", {
          type: "mouseReleased",
          x: over[0] + 80,
          y: over[1],
          button: "left",
          clickCount: 1,
        });
        const panned = await xRange(page);
        assert.ok(panned[0] < -0.5, `the pan moved the axis: ${panned}`);
        await timedRun(page);
        await scopePicture(page);
        near(await xRange(page), [0, 7], "the run after a pan");
      },
      { bin: STATION, flow: sineOn([], [{ from: ["sine", "y"], to: ["scope", "a"] }]) },
    ),
);

test(
  "the scratchpad: a Scope with a time window slides it along a paced run and a replay's playhead, and fits a finished run whole",
  { skip: missing, timeout: 240_000 },
  () =>
    onStation(
      "scratch-window",
      async (page, shot) => {
        await timedRun(page);
        // ⋯ › window 5 s
        await page.run(`document.querySelector('.pg-board .scope button[aria-label="More"]').click()`);
        await page.until("the Scope's menu", `document.querySelector(".pg-board .scope-pop")`, 5000);
        const win = `[...document.querySelectorAll(".pg-board .scope-pop label")].find((l) => l.textContent.trim().startsWith("window")).querySelector("input")`;
        await page.run(`${win}.select()`);
        await page.cmd("Input.insertText", { text: "5" });
        await page.run(`${win}.blur()`);
        await page.key("Escape", "Escape", 27);
        await length(page, "20");
        await timedRun(page);
        await scopePicture(page);
        await shot("window-end");
        near(await xRange(page), [0, 20], "a finished 20 s run, window 5 s");
        // in replay the window slides with the playhead, as Simulink's Scope does
        await seek(page, 0.5);
        await page.until(
          "the playhead at 10 s",
          `Math.abs(Number(document.querySelector('.notch-full [role=slider]').getAttribute("aria-valuenow")) - 10) < 0.3`,
        );
        await scopePicture(page);
        await shot("window-replay");
        const at10 = await playhead(page);
        near(await xRange(page), [at10 - 5, at10], "scrubbed to 10 s in replay");
        await leaveReplay(page);
        // paced at 1×: the 5 s window slides along with the run
        await length(page, "12");
        await inMore(page, () => choose(page, "Speed", "1×", `document.querySelector(".run-more-pop")`));
        await openNotch(page);
        await page.click(".notch-full .key", "Run");
        await page.until("the run started", `document.querySelector('.run-state[data-status="running"]')`, 5000);
        await page.until(
          "8 s into the run",
          `parseFloat(document.querySelector(".notch-full .run-time")?.textContent ?? "0") >= 8`,
          20000,
        );
        const [from, to] = await xRange(page);
        await shot("window-paced");
        assert.ok(
          Math.abs(to - from - 5) < 0.3 && to > 7.5 && to < 11,
          `mid-run, the Scope shows ${from.toFixed(2)}…${to.toFixed(2)} s, not a 5 s window ending near 8 s`,
        );
        await page.until("the run done", `document.querySelector('.run-state[data-status="done"]')`, 30000);
        await scopePicture(page);
        await shot("window-paced-end");
        near(await xRange(page), [0, 12], "the paced run, done");
        await seek(page, 0.75);
        await page.until(
          "the playhead at 9 s",
          `Math.abs(Number(document.querySelector('.notch-full [role=slider]').getAttribute("aria-valuenow")) - 9) < 0.3`,
        );
        await scopePicture(page);
        await shot("window-paced-replay");
        const at9 = await playhead(page);
        near(await xRange(page), [at9 - 5, at9], "the paced run scrubbed to 9 s");
      },
      { bin: STATION, flow: sineOn([], [{ from: ["sine", "y"], to: ["scope", "a"] }]) },
    ),
);

test(
  "the scratchpad: with nothing for the solver, Run settings disables it and says why",
  { skip: missing, timeout: 180_000 },
  () =>
    onStation(
      "scratch-unused",
      async (page) => {
        await timedRun(page);
        await runWith(page, async () => {
          await page.until("the reason", `document.querySelector(".run-settings .solver-unused")`);
          assert.match(
            await page.run<string>(`document.querySelector(".run-settings .solver-unused").textContent`),
            /nothing for the solver to integrate/,
          );
          assert.equal(
            await page.run<boolean>(
              `document.querySelector('.run-settings button.select[aria-label="Solver"]').disabled`,
            ),
            true,
          );
          assert.equal(
            await page.run<boolean>(
              `[...document.querySelectorAll(".run-settings .set-row input")].filter((i) => !i.closest(".set-row").textContent.match(/Length|Clock step|Refine|Output step/)).every((i) => i.disabled)`,
            ),
            true,
          );
        });
      },
      {
        bin: STATION, // a constant: nothing continuous in the flow
        flow: {
          flow: {
            nodes: [
              { id: "k", type: "constant", pos: [0, 0] },
              { id: "scope", type: "scope", pos: [400, 0] },
            ],
            edges: [{ from: ["k", "y"], to: ["scope", "a"] }],
          },
          run: { duration: 4, dt: 0.2 },
        },
      },
    ),
);
