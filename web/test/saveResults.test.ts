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
  assert.equal(nameProblem("motor.PBR"), "");
  assert.match(nameProblem(""), /name/);
  assert.match(nameProblem("runs/motor.csv"), /\.pbr/);
  assert.match(nameProblem("../motor.pbr"), /in this folder/);
  assert.match(nameProblem("/tmp/motor.pbr"), /in this folder/);
  assert.match(nameProblem("runs//motor.pbr"), /in this folder/);
  assert.match(nameProblem("runs/.motor.pbr"), /hidden/);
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
    "flow and station hashes, RK45 · dt 0.001 s settings, Simplicial 0.6.0, the run's time",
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
