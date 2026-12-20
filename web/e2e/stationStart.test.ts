// A waiting flow reads the existing station status record. Drive that record through a slow
// Podman and runtime start without starting or changing a host VM.
import assert from "node:assert/strict";
import fs from "node:fs";
import path from "node:path";
import { test } from "node:test";
import { spawnStation, startApp, tempDir, testEnv } from "./harness.ts";

test("a slow station start shows Podman and runtime phases, then clears on failure, retry and ready", async () => {
  const tmp = tempDir("station-start");
  const folder = path.join(tmp, "project");
  const runtime = path.join(tmp, "runtime");
  fs.mkdirSync(folder);
  const env = testEnv(tmp, { PAPERBOAT_RUNTIME_DIR: runtime });
  const app = await startApp(tmp, { folder, env, station: false });
  const record = path.join(runtime, `starting-${process.pid}.json`);
  const save = (state: "starting" | "failed", stage: string, error?: string) => {
    fs.mkdirSync(runtime, { recursive: true });
    const now = Date.now();
    const doc = {
      name: "station-start-fixture",
      dir: folder,
      port: app.station,
      pid: process.pid,
      state,
      stage,
      started_at_ms: now,
      updated_at_ms: now,
      ...(error ? { error } : {}),
    };
    const tmpFile = `${record}.tmp`;
    fs.writeFileSync(tmpFile, `${JSON.stringify(doc)}\n`);
    fs.renameSync(tmpFile, record);
  };

  try {
    await app.page.run(`location.href = ${JSON.stringify(app.url())}`);
    await app.page.until("idle retry text", `document.body.innerText.includes("retrying")`);

    save("starting", "podman");
    await app.page.until("Podman startup text", `document.body.innerText.includes("Starting Podman")`);
    assert.equal(await app.page.run(`document.body.innerText.includes("retrying")`), false);

    save("starting", "runtime:python@3.12");
    await app.page.until("Python runtime startup text", `document.body.innerText.includes("Starting Python 3.12")`);
    assert.equal(await app.page.run(`document.body.innerText.includes("retrying")`), false);

    fs.rmSync(record);
    await app.page.until("cancelled start to clear", `document.body.innerText.includes("retrying")`);
    save("starting", "runtime:julia@1.11.9");
    await app.page.cmd("Page.reload", { ignoreCache: true });
    await app.page.until(
      "reloaded Julia runtime startup text",
      `document.body.innerText.includes("Starting Julia 1.11.9")`,
    );
    assert.equal(await app.page.run(`document.body.innerText.includes("retrying")`), false);

    save("failed", "podman", "the Podman machine is missing");
    await app.page.until(
      "missing-machine failure text",
      `document.body.innerText.includes("station-start-fixture didn't start") && document.body.innerText.includes("the Podman machine is missing")`,
    );
    assert.equal(await app.page.run(`document.body.innerText.includes("retrying")`), false);

    save("starting", "runtime:python@3.12");
    await app.page.until("recovered startup text", `document.body.innerText.includes("Starting Python 3.12")`);
    const station = spawnStation(app.station, folder, env);
    app.kids.push(station);
    await app.page.until(
      "station ready",
      `document.body.innerText.includes("Flow") && !document.body.innerText.includes("Starting Python 3.12")`,
    );
  } finally {
    await app.stop();
  }
});
