// The run notch at rest (simplicial#204): the run's state as its key visual, and the fidelity in words.
import assert from "node:assert/strict";
import { test } from "node:test";
import { failureShown, fidelity, peekOf } from "../src/runNotch.ts";
import type { RunState } from "../src/engine.ts";

const run = (status: RunState["status"], progress: number, simTime?: number): RunState => ({
  id: "r1",
  status,
  progress,
  simTime,
});

test("none yet: ▶ Run, an empty grabber", () => {
  assert.deepEqual(peekOf(null, 6, null), { icon: "play", progress: 0, tone: "accent", text: "Run" });
});

test("running: a ring and the grabber fill with its progress, and its time", () => {
  assert.deepEqual(peekOf(run("running", 0.4), 6, null), {
    ring: 0.4,
    progress: 0.4,
    tone: "accent",
    text: "2.4",
    unit: "s",
  });
  // until cancelled: no end, so a full ring, no grabber, the run's own clock
  assert.deepEqual(peekOf(run("running", 0, 12.34), 0, null), {
    ring: 1,
    progress: null,
    tone: "accent",
    text: "12.3",
    unit: "s",
  });
});

test("a replay: the playhead in the grabber; done: ✓ and its length; failed: ⚠ in red; cancelled: where it stopped", () => {
  const replay = { active: true, playing: true, time: 1.5, from: 0, to: 6 };
  assert.deepEqual(peekOf(run("done", 1), 6, replay), {
    icon: "debug-pause",
    progress: 0.25,
    tone: "accent",
    text: "1.5",
    unit: "s",
  });
  assert.deepEqual(peekOf(run("done", 1), 6, null), {
    icon: "check",
    progress: 1,
    tone: "accent",
    text: "6.0",
    unit: "s",
  });
  assert.deepEqual(peekOf(run("failed", 0.5), 6, null), {
    icon: "error",
    progress: 0.5,
    tone: "danger",
    text: "failed",
  });
  assert.deepEqual(peekOf(run("cancelled", 0.5, 3), 6, null), {
    icon: "debug-stop",
    progress: 0.5,
    tone: "accent",
    text: "3.0",
    unit: "s",
  });
});

test("the fidelity: the solver the run uses and its clock step", () => {
  assert.equal(fidelity({}, { solver: "rk45", dt: 0.01 }), "RK45 · dt 0.01 s");
  assert.equal(fidelity({ solver: "euler", dt: 0.001 }, { solver: "rk45", dt: 0.01 }), "Euler · dt 0.001 s");
});

test("the fidelity's clock step is rounded as the app's other numbers are: four significant digits", () => {
  // example 08's camera at 60 frames a second: its station says dt = 1/60
  assert.equal(fidelity({}, { solver: "rk45", dt: 1 / 60 }), "RK45 · dt 0.01667 s");
  assert.equal(fidelity({ dt: 1 / 3 }, { solver: "rk45", dt: 0.01 }), "RK45 · dt 0.3333 s");
  assert.equal(fidelity({}, { solver: "rk45", dt: 0.1 + 0.2 }), "RK45 · dt 0.3 s");
  assert.equal(fidelity({}, { solver: "rk45", dt: 1e-5 }), "RK45 · dt 0.00001 s");
});

test("a failed run's replay: the playhead and the line take the place of its error while it replays (#289)", () => {
  const replay = { active: true, playing: false, time: 1, from: 0, to: 1.25 };
  assert.equal(failureShown(run("failed", 0.5), false, null), true);
  assert.equal(failureShown(run("failed", 0.5), false, replay), false);
  assert.equal(failureShown(run("failed", 0.5), true, null), false, "a new run is running");
  assert.equal(failureShown(run("done", 1), false, null), false);
});

test("a station reservation can be cancelled before the run starts", async () => {
  const { initial, reduce } = await import("../src/engine.ts");
  const waiting = reduce(initial, { type: "run.queued", run: "next" });
  assert.equal(waiting.run?.waiting, true);
  const cancel = reduce(waiting, { type: "run.finished", run: "next", status: "cancelled" });
  assert.equal(cancel.run?.status, "cancelled");
  assert.ok(!cancel.run?.waiting);
  const running = reduce(waiting, { type: "run.started", run: "next" });
  assert.ok(!running.run?.waiting);
  assert.equal(running.run?.status, "running");
});
