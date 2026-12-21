// A package replaced at the same path: the desktop selects the replacement's own host, so its computation is the new
// export's before any Save, an explicit Save writes the new reference, and the reopened flow reuses that host. The
// station is built from source (engine/tests/replacement-station) and run as the station host of the package: x' = u - k x,
// and the two exports differ only in k, so a host kept from the first export shows in the computed values.
import assert from "node:assert/strict";
import { createHash } from "node:crypto";
import { execFileSync, type ChildProcess } from "node:child_process";
import fs from "node:fs";
import net from "node:net";
import path from "node:path";
import { test } from "node:test";
import { chromium, type Page } from "playwright-core";
import {
  BUILD,
  browser,
  ENGINE,
  missing,
  port,
  removeTemp,
  ROOT,
  spawnServer,
  spawnStation,
  tempDir,
  testEnv,
  waitFor,
  waitForServer,
} from "./harness.ts";
import { shortcut } from "./shortcuts.ts";

const STATION_SOURCE = path.join(ROOT, "engine/tests/replacement-station");
const HOST = path.join(BUILD, "tests/paperboat_replacement_station");
const skip = missing || (!fs.existsSync(HOST) && "no replacement station (PAPERBOAT_BUILD_TESTS)");

const sha256 = (data: Buffer | string) => createHash("sha256").update(data).digest("hex");

/** Whether something accepts a connection on `port` now: a host that is still alive. */
const listening = (target: number) =>
  new Promise<boolean>((done) => {
    const socket = net.connect(target, "localhost");
    socket.once("connect", () => {
      socket.destroy();
      done(true);
    });
    socket.once("error", () => done(false));
  });

const stop = async (child: ChildProcess | undefined) => {
  if (!child || child.exitCode !== null || child.signalCode !== null) return;
  child.kill("SIGTERM");
  await new Promise<void>((done) => {
    const timer = setTimeout(() => {
      if (child.exitCode === null && child.signalCode === null) child.kill("SIGKILL");
      done();
    }, 5000);
    child.once("exit", () => {
      clearTimeout(timer);
      done();
    });
  });
};

test("desktop selects a same-path replacement, saves its reference, and reuses it on reopen", {
  skip,
  timeout: 300_000,
}, async () => {
  const tmp = tempDir("desktop-package-replacement");
  const hub = path.join(tmp, "hub");
  const source = path.join(tmp, "source", "tiny");
  const packageFile = path.join(hub, "tiny.pst");
  const flowPath = "flows/tiny.psf";
  const flowFile = path.join(hub, flowPath);
  const env = testEnv(tmp, { PAPERBOAT_STATION: HOST });
  fs.mkdirSync(source, { recursive: true });
  fs.mkdirSync(path.join(hub, "flows"), { recursive: true });
  for (const file of ["main.cpp", "descriptor.toml", "station.toml"])
    fs.copyFileSync(path.join(STATION_SOURCE, file), path.join(source, file));
  fs.writeFileSync(path.join(source, "CMakeLists.txt"), "project(tiny CXX)\n"); // what a C++ station's unpack checks for
  // The module the host is given with this package: the host here is the built station, which reads no module, so a
  // bare WebAssembly header stands in, with the facts a build writes beside it (scripts/package_station.py, module_sources).
  const moduleBytes = Buffer.from([0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00]);
  fs.writeFileSync(path.join(source, "station.wasm"), moduleBytes);
  fs.writeFileSync(
    path.join(source, "station.wasm.json"),
    JSON.stringify({
      abi: 2,
      build_image: "synthetic",
      sources: sha256(`main.cpp ${sha256(fs.readFileSync(path.join(source, "main.cpp")))}\n`),
      sha256: sha256(moduleBytes),
    }),
  );
  const unitK = fs.readFileSync(path.join(source, "descriptor.toml"), "utf8");
  assert.match(unitK, /props = \{ k = 1\.0 \}/, "the station's descriptor sets k");
  /** Packs the package at `tiny.pst` with this `k`: what an export of the same name and version at the same path does. */
  const repack = (k: number) => {
    fs.writeFileSync(
      path.join(source, "descriptor.toml"),
      unitK.replace("props = { k = 1.0 }", `props = { k = ${k}.0 }`),
    );
    const output = execFileSync(
      "python3",
      ["-I", path.join(ROOT, "scripts/package_station.py"), "pack", "--dir", source, "--out", packageFile],
      { cwd: ROOT, encoding: "utf8", env },
    );
    assert.equal(JSON.parse(output).ok, true, output);
    return sha256(fs.readFileSync(packageFile));
  };
  const firstSha = repack(1);
  const psf = {
    paperboat: 1,
    station: { name: "tiny", version: "0.1.0", sha256: firstSha, path: "../tiny.pst" },
    flow: {
      nodes: [
        { id: "constant-1", type: "constant", params: { value: 1 }, pos: [0, 0] },
        { id: "tiny-1", type: "tiny", params: {}, pos: [200, 0] },
        { id: "graph-y", type: "graph", params: {}, pos: [400, 0] },
      ],
      edges: [
        { from: ["constant-1", "y"], to: ["tiny-1", "u"] },
        { from: ["tiny-1", "y"], to: ["graph-y", "in"] },
      ],
    },
    run: { duration: 1, dt: 0.01, solver: "rk4" },
  };
  fs.writeFileSync(flowFile, `${JSON.stringify(psf, null, 2)}\n`);

  const web = await port();
  const scratchPort = await port();
  let scratch: ChildProcess | undefined;
  let server: ChildProcess | undefined;
  let chrome: Awaited<ReturnType<typeof chromium.launch>> | undefined;
  let context: Awaited<ReturnType<Awaited<ReturnType<typeof chromium.launch>>["newContext"]>> | undefined;
  const startPorts = new Set<number>();
  let findHost: ((target: string) => Promise<number | undefined>) | undefined;
  const starts: { path: string | null; sha256: string | null }[] = [];
  try {
    scratch = spawnStation(scratchPort, hub, env);
    server = spawnServer(web, hub, env);
    await waitForServer(web);
    const address = `http://127.0.0.1:${web}`;
    const startPackage = (target: string, digest: string) =>
      fetch(
        `${address}/__paperboat/station/start?${new URLSearchParams({ folder: hub, path: target, sha256: digest })}`,
        {
          method: "POST",
          headers: { "X-Paperboat-Page": "1" },
        },
      );
    const initialStartResponse = await startPackage("tiny.pst", firstSha);
    assert.equal(initialStartResponse.status, 200);
    const initialStart = (await initialStartResponse.json()) as { port: number };
    startPorts.add(initialStart.port);
    starts.push({ path: "tiny.pst", sha256: firstSha });
    const directFind = async (target: string) => {
      const query = new URLSearchParams({ folder: hub, path: target });
      const response = await fetch(`${address}/__paperboat/station/find?${query}`, {
        headers: { "X-Paperboat-Page": "1" },
      });
      return (await response.json()) as { found?: { port?: number; sha256?: string; path?: string } };
    };
    findHost = async (target) => (await directFind(target)).found?.port;
    await waitFor(
      "the first exact package host is registered",
      async () => (await directFind("tiny.pst")).found?.port === initialStart.port,
      20_000,
      50,
    );
    const foundBrowser = browser();
    assert.ok(foundBrowser);
    if (path.basename(foundBrowser[0]) === "flatpak") {
      const launcher = path.join(tmp, "chromium-launcher");
      fs.writeFileSync(
        launcher,
        `#!/bin/sh\nexec xvfb-run -a dbus-run-session -- "${foundBrowser[0]}" run --filesystem=${tmp} org.chromium.Chromium "$@"\n`,
        { mode: 0o755 },
      );
      chrome = await chromium.launch({ executablePath: launcher });
    } else chrome = await chromium.launch({ executablePath: foundBrowser[0], args: foundBrowser[1] });
    context = await chrome.newContext({ viewport: { width: 1400, height: 900 } });
    const page = await context.newPage();
    const samples: { port: number; node: string; t: number; v: number }[] = [];
    const finished: { port: number; status: string }[] = [];
    let fileWrites = 0;
    page.on("request", (request) => {
      const url = new URL(request.url());
      if (url.pathname.endsWith("/__paperboat/station/start"))
        starts.push({ path: url.searchParams.get("path"), sha256: url.searchParams.get("sha256") });
      if (request.method() === "POST" && url.pathname.endsWith("/__paperboat/hub/file")) fileWrites++;
    });
    /** What each station's socket says of a run: its Graph samples and how it finished, by the station's port. */
    const follow = (watched: Page) =>
      watched.on("websocket", (socket) => {
        const port = Number(/:(\d+)/.exec(socket.url())?.[1] ?? 0);
        socket.on("framereceived", ({ payload }) => {
          try {
            const message = JSON.parse(String(payload)) as Record<string, unknown>;
            const batch = message.type === "signals" && Array.isArray(message.list) ? message.list : [message];
            for (const item of batch) {
              if (
                item &&
                typeof item === "object" &&
                item.type === "signal" &&
                item.node === "graph-y" &&
                typeof item.t === "number" &&
                typeof item.v === "number"
              )
                samples.push({ port, node: "graph-y", t: item.t, v: item.v });
            }
            if (message.type === "run.finished" && typeof message.status === "string")
              finished.push({ port, status: message.status });
          } catch {
            /* A non-text frame does not carry a run sample. */
          }
        });
      });
    follow(page);

    const runningPort = (on: Page = page) => {
      const station = new URLSearchParams(new URL(on.url()).search).get("station") ?? "";
      return Number(/:(\d+)/.exec(station)?.[1] ?? 0);
    };
    const runAndCheck = async (expected: number, label: string, on: Page = page) => {
      const port = runningPort(on);
      const beforeSignals = samples.length;
      const beforeFinished = finished.filter((item) => item.port === port).length;
      await on.keyboard.press(shortcut("r"));
      await waitFor(
        `${label} computation`,
        () => finished.filter((item) => item.port === port).length > beforeFinished,
        90_000,
        50,
      );
      const trace = samples.slice(beforeSignals).filter((sample) => sample.port === port && sample.node === "graph-y");
      assert.equal(trace.length, 101, `${label} emitted one Graph sample per 0.01 s for one second`);
      const end = trace.find((sample) => Math.abs(sample.t - 1) < 1e-6);
      assert.ok(end, `${label} emitted its t=1 result`);
      assert.ok(Math.abs(end.v - expected) < 1e-5, `${label} y(1)=${end.v}, expected ${expected}`);
      assert.equal(finished.filter((item) => item.port === port).at(-1)?.status, "done");
      return { port, y: end.v, samples: trace.length };
    };
    const directOpen = (station: number) =>
      `${address}/?station=${encodeURIComponent(`ws://localhost:${station}`)}&open=${encodeURIComponent(`:${flowPath}`)}`;
    await page.goto(directOpen(initialStart.port));
    await page.waitForFunction(() => document.title.includes("tiny"));
    const oldPort = runningPort();
    await page.waitForFunction(() => document.querySelector(".pg-flow .sum")?.textContent?.includes("tiny.psf"));
    const firstRun = await runAndCheck(0.6321205588, "the first k=1 package");
    assert.equal(firstRun.port, oldPort);

    const replacementSha = repack(3);
    assert.notEqual(replacementSha, firstSha);
    assert.deepEqual(
      JSON.parse(fs.readFileSync(flowFile, "utf8")).station,
      psf.station,
      "re-export alone leaves the PSF reference unchanged",
    );
    const replacementSwitch = page.waitForURL((url) => url.searchParams.has("start"), {
      waitUntil: "domcontentloaded",
    });
    replacementSwitch.catch(() => {}); // a failure before it is awaited is that failure's, not an unhandled one
    await page.goto(directOpen(oldPort));
    await replacementSwitch;
    await page
      .waitForFunction(() => document.title.includes("tiny"), undefined, { timeout: 60_000 })
      .catch(async (error: unknown) => {
        const status = await fetch(`${address}/__paperboat/status`, { headers: { "X-Paperboat-Page": "1" } })
          .then((response) => response.text())
          .catch(() => "unavailable");
        throw new Error(
          `replacement station did not open: ${page.url()} ${await page.locator("body").textContent()} ${status} ${JSON.stringify(starts)}`,
          { cause: error },
        );
      });
    const newPort = runningPort();
    assert.notEqual(newPort, oldPort, "the replacement starts beside the old active session");
    await page.waitForFunction(() => document.body.textContent?.includes("changed since"));
    assert.deepEqual(
      JSON.parse(fs.readFileSync(flowFile, "utf8")).station,
      psf.station,
      "opening the changed package does not save it automatically",
    );
    assert.equal(fileWrites, 0, "opening the changed package has not issued a file Save");
    const replacement = await runAndCheck(0.3167376439, "the replacement k=3 package before Save");
    assert.equal(replacement.port, newPort);
    assert.equal(replacement.samples, 101);
    assert.doesNotMatch(await page.title(), /^● /, "the PSF has no fake edit before Save");
    startPorts.add(newPort);

    // The first export's host stays up beside it, and a window on it still computes that export (what was unpacked
    // after it is not what it runs).
    assert.equal(await listening(oldPort), true, "the first export's host is alive when the replacement is selected");
    const oldSession = await context.newPage();
    follow(oldSession);
    await oldSession.goto(`${address}/?station=${encodeURIComponent(`ws://localhost:${oldPort}`)}`);
    await oldSession.waitForFunction(() => document.title.includes("tiny"));
    const oldRun = oldSession.getByRole("button", { name: "Run", exact: true });
    await oldRun.waitFor();
    await waitFor("the first export's starter is runnable", () => oldRun.isEnabled(), 20_000, 50);
    const previous = await runAndCheck(0.6321205588, "the first export's host after the replacement", oldSession);
    assert.equal(previous.port, oldPort);
    await oldSession.close();

    // The digest of the export it replaced no longer starts anything: the start is refused, and the current host stays.
    const stale = await startPackage("tiny.pst", firstSha);
    assert.equal(stale.status, 409, "a start pinned to the replaced export's digest is refused");
    assert.equal((await directFind("tiny.pst")).found?.port, newPort, "the current package keeps its host");

    await page.keyboard.press(shortcut("s"));
    await waitFor(
      "ordinary Save records the new package digest",
      () => fileWrites === 1 && JSON.parse(fs.readFileSync(flowFile, "utf8")).station.sha256 === replacementSha,
      20_000,
      50,
    );
    assert.deepEqual(JSON.parse(fs.readFileSync(flowFile, "utf8")).station, {
      name: "tiny",
      version: "0.1.0",
      sha256: replacementSha,
      path: "../tiny.pst",
    });

    await page.goto(`${address}/?station=${encodeURIComponent(`ws://localhost:${scratchPort}`)}`);
    await page.waitForFunction(() => document.title.includes("scratchpad"));
    const startsBeforeReopen = starts.length;
    await page.goto(directOpen(scratchPort));
    const savedSwitch = page.waitForURL(
      (url) => {
        const station = url.searchParams.get("station") ?? "";
        return /:(\d+)/.exec(station)?.[1] === String(newPort);
      },
      { waitUntil: "domcontentloaded" },
    );
    savedSwitch.catch(() => {}); // as above
    await savedSwitch;
    await page.waitForFunction(() => document.title.includes("tiny"));
    await page.waitForFunction(() => document.querySelector(".pg-flow .sum")?.textContent?.includes("tiny.psf"));
    assert.equal(starts.length, startsBeforeReopen, "the exact unchanged package reuses its running host");
    const finding = await directFind(flowPath);
    assert.equal(finding.found?.port, newPort);
    assert.equal(finding.found?.sha256, replacementSha);
    assert.equal(finding.found?.path, "tiny.pst");
    const reopenedRun = await runAndCheck(0.3167376439, "the saved and reopened k=3 package");
    assert.equal(reopenedRun.port, newPort);
    assert.equal(starts.length, 2);
    assert.deepEqual(
      starts.map((start) => start.sha256),
      [firstSha, replacementSha],
    );
    const activeResponse = await fetch(`${address}/__paperboat/stations`, { headers: { "X-Paperboat-Page": "1" } });
    const active = (await activeResponse.json()) as { port?: number }[];
    assert.ok(
      active.some((station) => station.port === oldPort),
      "the old host remains active for its existing session",
    );
    assert.ok(
      active.some((station) => station.port === newPort),
      "the replacement host remains active for its flow",
    );

    // The same name, version and bytes at another path is another package: its own host, and neither answers for the other.
    fs.mkdirSync(path.join(hub, "other"));
    fs.copyFileSync(packageFile, path.join(hub, "other", "tiny.pst"));
    const copySha = sha256(fs.readFileSync(path.join(hub, "other", "tiny.pst")));
    assert.equal(copySha, replacementSha, "the copy is the replacement's bytes at another path");
    const copyResponse = await startPackage("other/tiny.pst", copySha);
    assert.equal(copyResponse.status, 200);
    const copyPort = ((await copyResponse.json()) as { port: number }).port;
    startPorts.add(copyPort);
    assert.notEqual(copyPort, newPort);
    await waitFor(
      "the copy's host is found at its own path",
      async () => (await directFind("other/tiny.pst")).found?.port === copyPort,
      20_000,
      50,
    );
    assert.equal((await directFind("tiny.pst")).found?.port, newPort, "the package at its own path keeps its host");
    assert.equal((await directFind(flowPath)).found?.port, newPort, "the saved flow keeps the host of its package");
  } finally {
    await context?.close();
    await chrome?.close();
    // every host this test's hub has, however far the test got: what the hub finds for its packages and its flow
    for (const target of ["tiny.pst", "other/tiny.pst", flowPath]) {
      try {
        const found = await findHost?.(target);
        if (found) startPorts.add(found);
      } catch {
        /* The server may be gone already. */
      }
    }
    for (const started of startPorts) {
      try {
        execFileSync(ENGINE, ["stop", String(started)], { cwd: hub, env, stdio: "ignore" });
      } catch {
        /* A host that already ended needs no stop. */
      }
    }
    await stop(scratch);
    await stop(server);
    removeTemp(tmp);
  }
});
