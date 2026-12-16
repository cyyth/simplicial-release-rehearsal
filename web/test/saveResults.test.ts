// Save results… (simplicial#466): what the dialog offers, the names it takes, and what it asks the engine to write.
import assert from "node:assert/strict";
import { test } from "node:test";
import type { RunState } from "../src/engine.ts";
import {
  carriesText,
  everyText,
  nameProblem,
  rangeText,
  resultsName,
  roundRange,
  saveBody,
  savedText,
  whyNoResults,
} from "../src/saveResults.ts";

const kept: RunState = {
  id: "run-1",
  progress: 1,
  status: "done",
  results: { spool: "20261214-101010-000-1-000000-run-1.pbr", guaranteed: false, tables: 2, signals: 6 },
};

test("why it can't: a run going, none yet, none kept, an example, no folder; else it can", () => {
  const can = { running: false, root: true, readOnly: "" };
  assert.match(whyNoResults(kept, { ...can, running: true }), /in progress/);
  assert.match(whyNoResults(null, can), /Run the flow first/);
  assert.match(whyNoResults({ ...kept, results: undefined }, can), /weren't kept/);
  assert.equal(whyNoResults(kept, { ...can, readOnly: "An example is read-only" }), "An example is read-only");
  assert.match(whyNoResults(kept, { ...can, root: false }), /Open a folder or hub/);
  assert.equal(whyNoResults(kept, can), "");
});

test("the name it offers, and the names it takes", () => {
  assert.equal(resultsName("flows/motor-control.psf"), "runs/motor-control.pbr");
  assert.equal(resultsName(null), "runs/results.pbr");
  assert.equal(nameProblem("runs/motor-step.pbr"), "");
  assert.match(nameProblem("runs/motor.PBR"), /\.pbr/, "the engine takes .pbr as it is written");
  assert.match(nameProblem(""), /name/);
  assert.match(nameProblem("runs/motor.csv"), /\.pbr/);
  assert.match(nameProblem("../motor.pbr"), /in this folder/);
  assert.match(nameProblem("/tmp/motor.pbr"), /in this folder/);
  assert.match(nameProblem("runs//motor.pbr"), /in this folder/);
  assert.match(nameProblem("runs/.motor.pbr"), /hidden/);
});

test("names the engine would refuse with words of its own are refused here first (#574)", () => {
  assert.match(nameProblem("node_modules/motor.pbr"), /node_modules/);
  assert.match(nameProblem("runs/Node_Modules/motor.pbr"), /node_modules/);
  assert.equal(nameProblem("runs/node_modules_old.pbr"), "");
  // a name of 255 bytes is the longest a disk takes; the engine writes it (its temporary name is short), a byte more not
  assert.equal(nameProblem(`runs/${"x".repeat(251)}.pbr`), "");
  assert.match(nameProblem(`runs/${"x".repeat(252)}.pbr`), /255 bytes/);
  assert.equal(nameProblem(`${"d".repeat(255)}/m.pbr`), "");
  assert.match(nameProblem(`${"d".repeat(256)}/m.pbr`), /255 bytes/);
  // bytes, not letters: 2 bytes each
  assert.match(nameProblem(`runs/${"é".repeat(126)}.pbr`), /255 bytes/);
  assert.equal(nameProblem(`runs/${"é".repeat(125)}.pbr`), "");
});

test("a backslash is no folder mark: the engine would name a file with it (#554 S6)", () => {
  assert.match(nameProblem("runs\\motor.pbr"), /with \//);
  assert.match(nameProblem("..\\motor.pbr"), /with \//);
  assert.match(nameProblem("runs/sub\\motor.pbr"), /with \//);
  assert.equal(nameProblem("runs/sub/motor.pbr"), "");
});

test("the file keeps the range the dialog says: the plot's noise is rounded off (#554)", () => {
  const noisy = [0.3999999999999999, 1.6000000000000003] as const;
  assert.deepEqual(roundRange(noisy), [0.4, 1.6]);
  assert.equal(rangeText(noisy), "0.4 – 1.6 s");
  assert.deepEqual(
    saveBody("s.pbr", { path: "r.pbr", monitors: null, range: noisy, parameters: true }).range,
    [0.4, 1.6],
  );
  assert.deepEqual(roundRange([0.8, 1.6]), [0.8, 1.6]);
  // never narrower than what is shown: the start down, the stop up
  assert.deepEqual(roundRange([0.4004, 1.6004]), [0.4, 1.61]);
  assert.deepEqual(roundRange([0.123456, 0.1239]), [0.123456, 0.1239]);
  // a range too short for six digits stays as it is, never a start that meets its stop
  assert.deepEqual(roundRange([1e-9, 2e-9]), [1e-9, 2e-9]);
});

test("a save writes over a file only when told to (#554 S2)", () => {
  const choice = { path: "r.pbr", monitors: null, range: null, parameters: true };
  assert.equal("replace" in saveBody("s.pbr", choice), false);
  assert.equal("replace" in saveBody("s.pbr", choice, false), false);
  assert.equal(saveBody("s.pbr", choice, true).replace, true);
});

test("the route's body: every monitor and the whole run leave theirs out", () => {
  assert.deepEqual(saveBody("s.pbr", { path: "r.pbr", monitors: null, range: null, parameters: true }), {
    run: "s.pbr",
    parameters: true,
  });
  assert.deepEqual(saveBody("s.pbr", { path: "r.pbr", monitors: ["scope"], range: [0.8, 1.6], parameters: false }), {
    run: "s.pbr",
    monitors: ["scope"],
    range: [0.8, 1.6],
    parameters: false,
  });
});

test("the dialog's words, as the mockup's", () => {
  assert.equal(everyText(3, kept.results), "3 · 6 signals · 2 rates");
  assert.equal(everyText(1, { ...kept.results!, signals: 1, tables: 1 }), "1 · 1 signal · 1 rate");
  assert.equal(everyText(2, undefined), "2");
  assert.equal(rangeText([0.8, 1.6]), "0.8 – 1.6 s");
  assert.equal(rangeText([0.123456, 0.1239]), "0.123456 – 0.1239 s");
  assert.equal(
    carriesText("RK45 · dt 0.001 s", "0.6.0"),
    "the flow as it ran, RK45 · dt 0.001 s settings, Simplicial 0.6.0, the run's time",
  );
  assert.equal(
    savedText({ path: "r.pbr", monitors: null, range: null, parameters: true }),
    "every monitor, the whole run",
  );
  assert.equal(
    savedText({ path: "r.pbr", monitors: ["a", "b"], range: [0.8, 1.6], parameters: true }),
    "2 monitors, 0.8 – 1.6 s",
  );
});
