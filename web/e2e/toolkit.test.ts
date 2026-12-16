// End to end: a station that needs an optional toolkit not installed (cart-pole: control and optimization). Its start
// fails before any build, naming the toolkit, and the wait screen offers one key that installs it; the install itself
// (a clone and a build) is stood in for: the page's request is checked, and the station is started again by it.
import assert from "node:assert/strict";
import { spawnSync } from "node:child_process";
import fs from "node:fs";
import path from "node:path";
import { test } from "node:test";
import {
  ENGINE,
  missing,
  port,
  ROOT,
  spawnServer,
  startApp,
  tempDir,
  testEnv,
  waitFor,
  waitForServer,
} from "./harness.ts";

const TOOLKIT = "meshop"; // in paperboat's toolkits.toml (the registry), optional; a checkout where it is installed skips this test
const skip = missing || (fs.existsSync(path.join(ROOT, "engine/toolkit", TOOLKIT)) && `${TOOLKIT} is installed here`);

test("a station that needs a toolkit not installed: its start says so before a build, and the wait screen offers Install", {
  skip,
  timeout: 120_000,
}, async () => {
  const tmp = tempDir("toolkit");
  const station = path.join(tmp, "needs-meshop"),
    run = path.join(tmp, "run");
  fs.mkdirSync(station);
  fs.mkdirSync(run);
  fs.writeFileSync(
    path.join(station, "station.toml"),
    '[station]\nformat = 0\nname = "needs-meshop"\nlanguage = "cpp"\nrun = "build/paperboat-needs"\ndescriptor = "descriptor.toml"\n',
  );
  fs.writeFileSync(path.join(station, "descriptor.toml"), 'domain = "needs"\n');
  fs.writeFileSync(path.join(station, "toolkit_requirements.toml"), `[[toolkits]]\nname = "${TOOLKIT}"\n`);
  // a build would fail in CMake's output, as cart-pole's did: the start must not get that far
  fs.writeFileSync(
    path.join(station, "CMakeLists.txt"),
    'cmake_minimum_required(VERSION 3.20)\nproject(needs)\nmessage(FATAL_ERROR "The meshop toolkit is not installed")\n',
  );
  const env = testEnv(tmp, { PAPERBOAT_RUNTIME_DIR: run });
  const at = await port();

  // the start, as `paperboat example open` runs it: it fails at once, with the toolkit named, and never runs cmake
  const start = spawnSync(ENGINE, ["start", station, "--port", String(at)], { env, encoding: "utf8", timeout: 60_000 });
  assert.equal(start.status, 1);
  assert.match(start.stderr, /needs the meshop toolkit, not installed \(simplicial toolkit install meshop\)/);
  assert.doesNotMatch(start.stdout + start.stderr, /FATAL_ERROR|configuring|cmake/);
  assert.equal(fs.existsSync(path.join(station, "build")), false, "no build");

  // the page's server, and no station: the page asks for the one on `at`
  const app = await startApp(tmp, { folder: tmp, env, station: false });
  const { page, web } = app;
  try {
    const { cmd, run: js, until, click } = page;
    const status = async () =>
      (
        (await (await fetch(`http://127.0.0.1:${web}/__paperboat/status`)).json()) as {
          stations: { port: number; missing?: string[] }[];
        }
      ).stations.find((s) => s.port === at);
    assert.deepEqual((await status())?.missing, [TOOLKIT], "the start's status names it");
    // the server's route installs only what a failed start on that port recorded
    const install = (p: number) =>
      fetch(`http://127.0.0.1:${web}/__paperboat/station/install?port=${p}`, {
        method: "POST",
        headers: { "X-Paperboat-Page": "1" },
      });
    const other = await port();
    assert.equal((await install(other)).status, 404, "no start on that port");
    const now = Date.now();
    fs.writeFileSync(
      path.join(run, "starting-999999.json"),
      JSON.stringify({
        name: "x",
        dir: station,
        port: other,
        pid: 999999,
        state: "failed",
        stage: "prepare",
        started_at_ms: now,
        updated_at_ms: now,
        error: "needs",
        missing: ["nosuchtoolkit"],
      }),
    );
    // answered at once (#136): the install goes on in the background, and the start's status says how it went
    assert.equal((await install(other)).status, 202);
    /** The start on `p` as the page server on `server` has it, once its install said how it went: failed, for
     *  another reason than the toolkit it needs. */
    const failedOf = async (p: number, server = web) => {
      let s: { port: number; state: string; error?: string } | undefined;
      await waitFor(`the start on ${p} to fail`, async () => {
        s = (
          (await (await fetch(`http://127.0.0.1:${server}/__paperboat/status`)).json()) as {
            stations: { port: number; state: string; error?: string }[];
          }
        ).stations.find((x) => x.port === p && x.state === "failed" && x.error !== "needs");
        return !!s;
      });
      return s;
    };
    assert.match((await failedOf(other))?.error ?? "", /nosuchtoolkit: unknown toolkit/);
    // answered, the failure is gone before the restart writes its own record (a status read in between saw "failed"):
    // one whose toolkit is there already (builtin) needs no install, so the route restarts it at once
    const again = await port(),
      answered = path.join(run, "starting-999998.json");
    fs.writeFileSync(
      answered,
      JSON.stringify({
        name: "x",
        dir: station,
        port: again,
        pid: 999998,
        state: "failed",
        stage: "prepare",
        started_at_ms: now,
        updated_at_ms: now,
        error: "needs",
        missing: ["builtin"],
      }),
    );
    assert.equal((await install(again)).status, 202);
    assert.equal(fs.existsSync(answered), false, "the answered failure's record is still there");

    // an install that throws (a registry it can't read) fails its start, and the server stays up
    const broken = path.join(tmp, "broken"),
      brokenRun = path.join(tmp, "broken-run"),
      web2 = await port(),
      third = await port();
    fs.mkdirSync(broken);
    fs.mkdirSync(brokenRun);
    fs.writeFileSync(path.join(broken, "toolkits.toml"), "[[toolkits]\nname = \n");
    app.kids.push(spawnServer(web2, tmp, { ...env, PAPERBOAT_RUNTIME_DIR: brokenRun, PAPERBOAT_DATA_DIR: broken }));
    await waitForServer(web2);
    fs.writeFileSync(
      path.join(brokenRun, "starting-999997.json"),
      JSON.stringify({
        name: "x",
        dir: station,
        port: third,
        pid: 999997,
        state: "failed",
        stage: "prepare",
        started_at_ms: now,
        updated_at_ms: now,
        error: "needs",
        missing: ["meshop"],
      }),
    );
    assert.equal(
      (
        await fetch(`http://127.0.0.1:${web2}/__paperboat/station/install?port=${third}`, {
          method: "POST",
          headers: { "X-Paperboat-Page": "1" },
        })
      ).status,
      202,
    );
    assert.match((await failedOf(third, web2))?.error ?? "", /the install stopped/);

    // the install stood in for: what the page asks of its server, kept for the test
    await cmd("Page.addScriptToEvaluateOnNewDocument", {
      source: `{ const real = window.fetch; window.asked = [];
      window.fetch = (url, init) => String(url).startsWith("/__paperboat/station/install") ? (window.asked.push(String(url)), Promise.resolve(new Response("{}"))) : real(url, init); }`,
    });
    await cmd("Page.navigate", { url: `${app.base}/?station=ws://localhost:${at}` });
    await until(
      "the wait screen's reason",
      `document.body.innerText.includes("needs-meshop didn't start") && document.body.innerText.includes("needs the meshop toolkit")`,
      30000,
    );
    await until(
      "Install",
      `[...document.querySelectorAll(".splash-more .key")].some((k) => k.textContent.trim() === "Install meshop")`,
    );
    await click(".splash-more .key", "Install meshop");
    await until("the page's request", `window.asked.length === 1`);
    assert.deepEqual(await js<string[]>(`window.asked`), [`/__paperboat/station/install?port=${at}`]);
    assert.deepEqual(page.errors, []);
  } finally {
    await app.stop();
  }
});
