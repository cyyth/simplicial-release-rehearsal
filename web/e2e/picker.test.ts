// End to end: Choose a station when Simplicial starts with no file (#88). The page then tries its own host, the page's
// server, which takes Julix's WebSocket (#84) but isn't a station: it closes the page's, and the page asks. Picking a
// station from the list opens it, and so does Open .pst… on a station package. A window opened on a .psf goes to the
// flow's station and never asks, and so does an example's (Ctrl K › Open example: `paperboat example open`, #99).
import assert from "node:assert/strict";
import { spawn, spawnSync, type ChildProcess } from "node:child_process";
import fs from "node:fs";
import net from "node:net";
import path from "node:path";
import { test } from "node:test";
import {
  connect,
  ENGINE,
  missing,
  ROOT,
  shot,
  sleep,
  spawnBrowser,
  spawnServer,
  spawnStation,
  STATION,
  stopAll,
  tempDir,
  waitFor,
  waitForServer,
} from "./harness.ts";

/** The ports the picker looks on (51301–51312) that nothing listens on, the last first: the owner's scratchpad may hold
 *  51301. Not one an earlier test here had: its connections wait out TIME-WAIT, which Node's check (SO_REUSEADDR) passes
 *  and a station's bind doesn't. */
const had = new Set<number>();
async function pickerPorts() {
  const out: number[] = [];
  for (let p = 51312; p > 51301; p--) {
    if (had.has(p)) continue;
    const free = await new Promise<boolean>((ok) => {
      const s = net
        .createServer()
        .once("error", () => ok(false))
        .listen(p, "127.0.0.1", () => s.close(() => ok(true)));
    });
    if (free) out.push(p);
  }
  return out;
}

/** A port nothing listens on, as the system hands one out: harness.ts's `port()` is a random guess, which another test
 *  running alongside can take too. */
const freePort = () =>
  new Promise<number>((ok, no) => {
    const s = net
      .createServer()
      .once("error", no)
      .listen(0, "127.0.0.1", () => {
        const p = (s.address() as net.AddressInfo).port;
        s.close(() => ok(p));
      });
  });

/** paperboatd: $PAPERBOATD, else on PATH; "" when it isn't installed. */
const PAPERBOATD =
  process.env.PAPERBOATD ||
  ((process.env.PATH ?? "")
    .split(path.delimiter)
    .map((d) => path.join(d, "paperboatd"))
    .find((f) => fs.existsSync(f)) ??
    "");

/** Whether `url` says hello (a station listening). */
const hello = (url: string) =>
  new Promise<boolean>((done) => {
    const ws = new WebSocket(url);
    const end = (ok: boolean) => {
      clearTimeout(t);
      ws.onmessage = ws.onerror = ws.onclose = null;
      ws.close();
      done(ok);
    };
    const t = setTimeout(() => end(false), 2000);
    ws.onerror = ws.onclose = () => end(false);
    ws.onmessage = (e) => {
      try {
        if (JSON.parse(String(e.data)).type === "hello") end(true);
      } catch {
        /* not ours: wait for the hello */
      }
    };
  });

/** A page server, a scratchpad on a port the picker looks on and a browser, all the test's own; `daemon`: a paperboatd
 *  too (its socket, PAPERBOAT_RUNTIME_DIR, and its state), so a python station's runtime never comes from the developer's;
 *  "broken": one whose only backend fails, as a podman that can't start does; `example`: the page's server on an example
 *  (a station folder: C++, or the remote test station in python), as `paperboat example open` starts it. */
async function start(t: string, o: { daemon?: boolean | "broken"; example?: "cpp" | "python" } = {}) {
  const tmp = tempDir(t);
  const folder = path.join(tmp, "flows");
  fs.mkdirSync(folder);
  fs.writeFileSync(
    path.join(folder, "one.psf"),
    `${JSON.stringify(
      {
        paperboat: 1,
        station: { name: "scratchpad" },
        flow: { nodes: [{ id: "c1", type: "constant", params: {}, pos: [0, 0] }], edges: [] },
      },
      null,
      2,
    )}\n`,
  );
  // HOME too: a .pst the page starts unpacks into ~/.paperboat/stations
  const env = {
    ...process.env,
    HOME: path.join(tmp, "home"),
    PAPERBOAT_HOME: path.join(tmp, "home"),
    PAPERBOAT_ROOT: ROOT,
    PAPERBOAT_BIN: "/bin/false",
  };
  const kids: ChildProcess[] = [];
  // a runtime dir of its own: its stations' records (#97), and a paperboatd's socket, whose path has a length limit
  // (remote_test.cpp's): a short folder
  const run = fs.mkdtempSync("/tmp/pbrt-e2e-");
  Object.assign(env, { PAPERBOAT_RUNTIME_DIR: run });
  let daemon: ChildProcess | undefined;
  if (o.daemon) {
    Object.assign(env, { PAPERBOATD });
    // HOME as the developer's, podman the sandbox's (its images kept between runs); the socket and the state its own
    // broken: podman its only backend, and a podman whose `info` fails (the journeys' once: no pause process)
    const stub = path.join(tmp, "stub");
    if (o.daemon === "broken") {
      fs.mkdirSync(stub);
      fs.writeFileSync(
        path.join(stub, "podman"),
        "#!/bin/sh\necho 'Error: unable to create a new pause process' >&2\nexit 125\n",
        { mode: 0o755 },
      );
    }
    const broken =
      o.daemon === "broken"
        ? { PAPERBOAT_BACKENDS: "podman", PATH: `${stub}${path.delimiter}${process.env.PATH}` }
        : {};
    daemon = spawn(PAPERBOATD, ["--socket", path.join(run, "control.sock"), "--state", path.join(run, "state")], {
      env: { ...process.env, ...broken, PAPERBOAT_RUNTIME_DIR: run },
      stdio: "ignore",
    });
    try {
      await waitFor("our paperboatd's socket", () => fs.existsSync(path.join(run, "control.sock")), 20_000);
    } catch (e) {
      daemon.kill("SIGKILL");
      fs.rmSync(run, { recursive: true, force: true });
      throw e;
    }
  }
  // our station: on the first of those ports it binds (another test's may have taken one since), saying hello
  let station = 0;
  for (const p of await pickerPorts()) {
    had.add(p);
    const kid = spawnStation(p, folder, env);
    kids.push(kid);
    for (let i = 0; i < 120 && kid.exitCode === null && !(await hello(`ws://127.0.0.1:${p}`)); i++) await sleep(250);
    if (kid.exitCode === null && (await hello(`ws://127.0.0.1:${p}`))) {
      station = p;
      break;
    }
    kid.kill();
  }
  // an example: a C++ station folder, its program the built scratchpad (named so, the engine builds no other), or a
  // python one (the remote test station's, its runtime from our paperboatd)
  const example = path.join(tmp, "examples", o.example === "python" ? "remote-python" : "scratchpad");
  if (o.example === "python")
    fs.cpSync(path.join(ROOT, "engine/tests/remote-stations/python"), example, { recursive: true });
  else if (o.example) {
    fs.mkdirSync(example, { recursive: true });
    fs.writeFileSync(path.join(example, "CMakeLists.txt"), "");
    fs.writeFileSync(
      path.join(example, "station.toml"),
      `[station]\nformat = 0\nname = "scratchpad"\nversion = "0.0.1-e2e"\nlanguage = "cpp"\nrun = ${JSON.stringify(STATION)}\n`,
    );
  }
  const [web, debug] = [await freePort(), await freePort()];
  kids.push(
    o.example
      ? spawnServer(web, example, { ...env, PAPERBOAT_EXAMPLE: `simplicial/${path.basename(example)}` })
      : spawnServer(web, folder, env),
  );
  kids.push(spawnBrowser(tmp, debug));
  const stop = async (page?: Awaited<ReturnType<typeof connect>>) => {
    await stopAll(kids, page);
    spawnSync("pkill", ["-f", "--", `start ${folder}/`]); // a station the page started (Open .pst…), and its host
    spawnSync("pkill", ["-f", "--", `start ${example} `]); // the example's
    for (let i = 0; i < 40 && spawnSync("pgrep", ["-f", "--", `${tmp}/home/.paperboat/stations/`]).status === 0; i++)
      await sleep(250);
    spawnSync("pkill", ["-9", "-f", "--", `${tmp}/home/.paperboat/stations/`]);
    await sleep(500);
    if (daemon) {
      // it stops the runtimes it started
      const gone = new Promise((r) => daemon!.once("exit", r));
      daemon.kill("SIGTERM");
      if (daemon.exitCode === null && daemon.signalCode === null) await Promise.race([gone, sleep(10000)]);
      daemon.kill("SIGKILL");
    }
    // a station stopped leaves its record (the runtime dir is ours): one the page started is stopped by it
    for (const f of fs.readdirSync(run)) {
      try {
        const r = JSON.parse(fs.readFileSync(path.join(run, f), "utf8")) as { pid?: number; cwd?: string };
        if (r.cwd?.startsWith(tmp) && r.pid)
          try {
            process.kill(r.pid);
          } catch {
            /* gone */
          }
      } catch {
        /* not a record */
      }
    }
    fs.rmSync(run, { recursive: true, force: true });
    fs.rmSync(tmp, { recursive: true, force: true });
  };
  let page;
  if (!station) {
    await stop();
    assert.fail("no station of ours on 51302–51312");
  }
  try {
    page = await connect(debug);
  } catch (e) {
    await stop();
    throw e;
  }
  const base = `http://127.0.0.1:${web}`;
  try {
    await waitForServer(web, 60_000);
  } catch (e) {
    await stop(page);
    throw e;
  }
  return { page, base, station, folder, example, env, run, stop: () => stop(page) };
}

const picker = `[...document.querySelectorAll("[role=dialog], dialog")].find((d) => d.textContent.includes("Choose a station"))`;

test("with no file, Choose a station shows, and picking one opens it", {
  skip: missing,
  timeout: 120_000,
}, async () => {
  const { page, base, station, stop } = await start("picker");
  try {
    const { cmd, run, until } = page;
    // as `paperboat app open simplicial` and the Launcher's Open: the page's server's address, nothing more
    await cmd("Page.navigate", { url: `${base}/` });
    await until("Choose a station", picker, 20000);
    const row = `.stations-row .stations-url`;
    await until(
      "our station in the list",
      `[...document.querySelectorAll("${row}")].some((e) => e.textContent === "localhost:${station}")`,
      20000,
    );
    await run(
      `[...document.querySelectorAll(".stations-row")].find((b) => b.textContent.includes("localhost:${station}")).click()`,
    );
    await until(
      "the station to open",
      `location.search.includes("station=ws") && !document.querySelector(".splash") && !(${picker})`,
      30000,
    );
    assert.equal(new URLSearchParams(await run<string>("location.search")).get("station"), `ws://localhost:${station}`);
  } finally {
    await stop();
  }
});

// #574: a scratchpad on the scratchpad's port that this Simplicial has no record of is another Simplicial's. Choose a
// station doesn't list it, and a flow on the scratchpad says who has the port, not that it can't be found.
test("another Simplicial's scratchpad on port 51301 isn't taken for this one's", {
  skip: missing,
  timeout: 120_000,
}, async () => {
  const { page, base, station, folder, env, run: records, stop } = await start("other");
  const theirs = fs.mkdtempSync("/tmp/pbrt-e2e-");
  // on a free port, which the page reaches as 51301: a test that bound 51301 would keep the next station off it (TIME-WAIT)
  const at = await freePort();
  const other = spawnStation(at, folder, { ...env, PAPERBOAT_RUNTIME_DIR: theirs });
  try {
    await waitFor("the other scratchpad", () => hello(`ws://127.0.0.1:${at}`), 30_000);
    const { cmd, run, until } = page;
    await cmd("Page.addScriptToEvaluateOnNewDocument", {
      source: `{ const Real = WebSocket; window.WebSocket = class extends Real {
        constructor(url, protocols) { super(String(url).replace(/^ws:\\/\\/localhost:51301$/, "ws://localhost:${at}"), protocols); } }; }`,
    });
    // SIMPLICIAL_E2E_SHOTS=<folder>: what it says, light and dark
    const shots = async (name: string) => {
      for (const value of process.env.SIMPLICIAL_E2E_SHOTS ? ["dark", "light"] : []) {
        await cmd("Emulation.setEmulatedMedia", { features: [{ name: "prefers-color-scheme", value }] });
        await until(value, `document.documentElement.dataset.theme === "${value}"`);
        await sleep(400); // the theme's cross-fade
        await shot(page, `${name}-${value}`);
      }
    };
    await cmd("Page.navigate", { url: `${base}/` });
    await until("Choose a station", picker, 20000);
    const list = `${picker}?.querySelector(".stations-list")?.textContent ?? ""`;
    await until("that it is another's", `(${list}).includes("Another scratchpad is using port 51301")`, 20000);
    await until("our station in the list", `(${list}).includes("localhost:${station}")`, 20000);
    assert.doesNotMatch(await run<string>(list), /localhost:51301/);
    await shots("picker-other-scratchpad");

    // ours gone: the flow's scratchpad is nowhere but on 51301
    process.kill(JSON.parse(fs.readFileSync(path.join(records, `station-${station}.json`), "utf8")).pid);
    await waitFor("our station to stop", async () => !(await hello(`ws://127.0.0.1:${station}`)), 20_000);
    await cmd("Page.navigate", { url: `${base}/?open=:one.psf` });
    await until(
      "who has the port",
      `document.body.innerText.includes("Another scratchpad is using port 51301")`,
      30000,
    );
    const said = await run<string>("document.body.innerText");
    assert.match(said, /Stop the other one, then restart Simplicial\./);
    assert.doesNotMatch(said, /Can't find/);
    await shots("flow-other-scratchpad");
  } finally {
    other.kill();
    await stop();
    fs.rmSync(theirs, { recursive: true, force: true });
  }
});

test("opening a .psf goes to its flow and never asks for a station", { skip: missing, timeout: 120_000 }, async () => {
  const { page, base, station, stop } = await start("psf");
  try {
    const { cmd, run, until } = page;
    const flowHead = `document.querySelector(".pg-flow .sum")?.textContent ?? ""`;
    // watch the whole way in: the picker never shows, not even for a frame
    await cmd("Page.addScriptToEvaluateOnNewDocument", {
      source: `addEventListener("DOMContentLoaded", () => new MutationObserver(() => {
      if (${picker}) sessionStorage.setItem("asked", "1"); }).observe(document.body, { childList: true, subtree: true }))`,
    });
    // where opening a .psf lands (switchTo, after the flow's station is found): its station and the file. Not ?open= alone:
    // the find by name would take whatever scratchpad runs on this machine first, the owner's too
    await cmd("Page.navigate", { url: `${base}/?station=ws://localhost:${station}&open=:one.psf` });
    await until("the flow to open", `(${flowHead}).startsWith("one.psf")`, 40000);
    await sleep(1500); // the picker would ask in this time: it must not
    assert.equal(
      await run<boolean>(`!!sessionStorage.getItem("asked") || !!(${picker})`),
      false,
      "no Choose a station",
    );
    assert.equal(
      new URLSearchParams(await run<string>("location.search")).get("station"),
      `ws://localhost:${station}`,
      "on the flow's station",
    );
  } finally {
    await stop();
  }
});

test("an example's window opens on its own station, never the picker, and a reload finds it again", {
  skip: missing,
  timeout: 240_000,
}, async () => {
  const { page, base, station, example, run: records, stop } = await start("example", { example: "cpp" });
  try {
    const { cmd, run, until } = page;
    await cmd("Page.addScriptToEvaluateOnNewDocument", {
      source: `addEventListener("DOMContentLoaded", () => new MutationObserver(() => {
      if (${picker}) sessionStorage.setItem("asked", "1"); }).observe(document.body, { childList: true, subtree: true }))`,
    });
    // as `paperboat example open` opens its window: the page's server on the example's folder, ?example= and nothing more
    await cmd("Page.navigate", { url: `${base}/?example=simplicial/scratchpad&name=Scratchpad` });
    await until(
      "the example on a station",
      `location.search.includes("station=ws") && !document.querySelector(".splash")`,
      90000,
    );
    await until(
      "its banner",
      `[...document.querySelectorAll("[role=note]")].some((n) => n.textContent.includes("read-only"))`,
      20000,
    );
    const q = new URLSearchParams(await run<string>("location.search"));
    assert.notEqual(q.get("station"), `ws://localhost:${station}`, "its own station, not the one running");
    assert.match(q.get("start") ?? "", /"path":"scratchpad"/, `started from the example's folder: ${q}`);
    assert.equal(q.get("example"), "simplicial/scratchpad", "still the example");
    assert.equal(
      await run<boolean>(`!!sessionStorage.getItem("asked") || !!(${picker})`),
      false,
      "no Choose a station",
    );

    // loaded again, three times: the station running for the example, never one more (the review of #100)
    const url = `${base}/?example=simplicial/scratchpad&name=Scratchpad`;
    for (let i = 0; i < 3; i++) {
      await cmd("Page.navigate", { url });
      await until(
        `load ${i + 2} on a station`,
        `location.search.includes("station=ws") && !document.querySelector(".splash")`,
        60000,
      );
      assert.equal(
        new URLSearchParams(await run<string>("location.search")).get("station"),
        q.get("station"),
        `load ${i + 2}: the same station`,
      );
    }
    const ours = fs
      .readdirSync(records)
      .filter((f) => f.startsWith("station-"))
      .filter((f) => {
        try {
          const r = JSON.parse(fs.readFileSync(path.join(records, f), "utf8"));
          return r.cwd === example && !r.page;
        } catch {
          return false;
        } // not the page's server's
      });
    assert.equal(ours.length, 1, `one station for the example: ${ours.join(", ")}`);
  } finally {
    await stop();
  }
});

// A python example (#100's smoke run): its runtime from our paperboatd, the station says hello and runs; and when paperboatd
// can't give one, the window says why instead of waiting on the station for ever.
const needsDaemon = missing || (!PAPERBOATD && "no paperboatd: install Paperboat or set PAPERBOATD");
test("a python example's window opens on its own station, and it runs", {
  skip: needsDaemon,
  timeout: 240_000,
}, async () => {
  const { page, base, run: daemonDir, stop } = await start("example-py", { daemon: true, example: "python" });
  try {
    const { cmd, run, until, key } = page;
    await cmd("Page.navigate", { url: `${base}/?example=simplicial/remote-python&name=Remote` });
    await until(
      "the example on its station",
      `location.search.includes("station=ws") && !document.querySelector(".splash")`,
      180000,
    );
    await until("remote-python's hello", `document.body.innerText.includes("remote-python")`, 20000);
    assert.match(
      new URLSearchParams(await run<string>("location.search")).get("start") ?? "",
      /"path":"remote-python"/,
    );
    assert.ok(fs.readdirSync(path.join(daemonDir, "state", "leases")).length > 0, "a lease from our paperboatd");
    await sleep(1500); // the starter settles (projectSession.ts)
    await key("r", "KeyR", 82, 2);
    await until(
      "the run to end",
      `document.querySelector(".run-status.status-done, .run-status.status-failed")`,
      60000,
    );
    assert.equal(
      await run<boolean>(`!!document.querySelector(".run-status.status-done")`),
      true,
      "the run is done, not failed",
    );
  } finally {
    await stop();
  }
});

test("a python example whose runtime paperboatd can't start says so", {
  skip: needsDaemon,
  timeout: 120_000,
}, async () => {
  const { page, base, stop } = await start("example-nort", { daemon: "broken", example: "python" });
  try {
    const { cmd, until } = page;
    await cmd("Page.navigate", { url: `${base}/?example=simplicial/remote-python&name=Remote` });
    await until(
      "it says it didn't start, and why",
      // paperboat's words: before 0.9.0 "no backend can run python@3.12: podman: …"; from it one sentence,
      // "python 3.12 can't run here, as podman is installed but not running: start podman" (paperboat#620)
      `document.body.innerText.includes("didn't start") && (document.body.innerText.includes("no backend can run python") || /python \\S+ can't run here, as /.test(document.body.innerText))`,
      60000,
    );
  } finally {
    await stop();
  }
});

// A python station's runtime comes from paperboatd (as remote_test.cpp's), our own: skipped where it isn't installed (CI).
test("with no file, Open .pst… on a station package opens its station", {
  skip: missing || (!PAPERBOATD && "no paperboatd: install Paperboat or set PAPERBOATD"),
  timeout: 240_000,
}, async () => {
  const { page, base, folder, env, run: daemonDir, stop } = await start("pst", { daemon: true });
  try {
    const { cmd, run, until, click, key } = page;
    // a .pst as Articula's Export station… makes one: the remote test station (python), packed
    const pst = path.join(folder, "remote-python-0.1.0.pst");
    const packed = spawnSync(ENGINE, ["pack", path.join(ROOT, "engine/tests/remote-stations/python")], {
      cwd: folder,
      env,
      encoding: "utf8",
    });
    assert.ok(fs.existsSync(pst), `pack: ${packed.stdout}${packed.stderr}`);
    await cmd("Page.navigate", { url: `${base}/` });
    await until("Choose a station", picker, 20000);
    await click(".stations-window .key", "Open .pst");
    // no hub and no Paperboat window here: the path typed
    await until("the path to type", `document.querySelector('input[aria-label$="path"]')`);
    await run(`document.querySelector('input[aria-label$="path"]').select()`);
    await cmd("Input.insertText", { text: pst });
    await key("Enter", "Enter", 13);
    await until(
      "the station to open",
      `location.search.includes("station=ws") && !document.querySelector(".splash") && !(${picker})`,
      180000,
    );
    await until("remote-python's hello", `document.body.innerText.includes("remote-python")`, 20000);
    // its runtime is a lease of our paperboatd's, not of one the developer runs
    assert.ok(fs.readdirSync(path.join(daemonDir, "state", "leases")).length > 0, "a lease from our paperboatd");
    // and the picker lists it next time, as a .pst opened lately
    await cmd("Page.navigate", { url: `${base}/` });
    await until("Choose a station again", picker, 20000);
    await until(
      "the recent .pst",
      `[...document.querySelectorAll(".stations-row")].some((b) => b.title === ${JSON.stringify(pst)})`,
      10000,
    );
  } finally {
    await stop();
  }
});
