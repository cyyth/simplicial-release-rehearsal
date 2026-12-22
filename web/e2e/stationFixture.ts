// What the station page's browser tests (stationPage.test.ts) stand on: a station package (the test station of
// engine/tests/replacement-station, named "tiny", run as the host of its package), flows that name it, a stand-in
// `paperboat` that lists a hub, the processes that serve them, and a browser. Every folder is the test's own.
import assert from "node:assert/strict";
import { type ChildProcess, execFileSync, spawn } from "node:child_process";
import { createHash } from "node:crypto";
import fs from "node:fs";
import net from "node:net";
import path from "node:path";
import { chromium, type Browser, type BrowserContext } from "playwright-core";
import {
  BUILD,
  browser,
  ENGINE,
  missing,
  port,
  ROOT,
  spawnServer,
  spawnStation,
  testEnv,
  waitFor,
  waitForServer,
} from "./harness.ts";

export const STATION_SOURCE = path.join(ROOT, "engine/tests/replacement-station");
export const HOST = path.join(BUILD, "tests/paperboat_replacement_station");
export const skip = missing || (!fs.existsSync(HOST) && "no replacement station (PAPERBOAT_BUILD_TESTS)");

export const sha256 = (data: Buffer | string) => createHash("sha256").update(data).digest("hex");

/** Packs the test station as `file` (its own folder made): the package the host runs, as scripts/package_station.py makes it. */
export function packStation(tmp: string, file: string, env: NodeJS.ProcessEnv, k = 1): string {
  const source = fs.mkdtempSync(path.join(tmp, "source-"));
  for (const name of ["main.cpp", "descriptor.toml", "station.toml"])
    fs.copyFileSync(path.join(STATION_SOURCE, name), path.join(source, name));
  fs.writeFileSync(path.join(source, "CMakeLists.txt"), "project(tiny CXX)\n"); // what a C++ station's unpack checks for
  // the module the package carries: the host here is the built station, which reads none, so a bare WebAssembly header
  // stands in, with the facts a build writes beside it
  const module = Buffer.from([0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00]);
  fs.writeFileSync(path.join(source, "station.wasm"), module);
  fs.writeFileSync(
    path.join(source, "station.wasm.json"),
    JSON.stringify({
      abi: 2,
      build_image: "synthetic",
      sources: sha256(`main.cpp ${sha256(fs.readFileSync(path.join(source, "main.cpp")))}\n`),
      sha256: sha256(module),
    }),
  );
  const descriptor = fs.readFileSync(path.join(source, "descriptor.toml"), "utf8");
  fs.writeFileSync(
    path.join(source, "descriptor.toml"),
    descriptor.replace("props = { k = 1.0 }", `props = { k = ${k}.0 }`),
  );
  fs.mkdirSync(path.dirname(file), { recursive: true });
  const output = execFileSync(
    "python3",
    ["-I", path.join(ROOT, "scripts/package_station.py"), "pack", "--dir", source, "--out", file],
    { cwd: ROOT, encoding: "utf8", env },
  );
  assert.equal(JSON.parse(output).ok, true, output);
  return sha256(fs.readFileSync(file));
}

/** A flow file naming a package: `station` as its header has it. `at`: when it was last written (seconds). */
export function writeFlow(root: string, rel: string, station: object, at?: number) {
  const file = path.join(root, rel);
  fs.mkdirSync(path.dirname(file), { recursive: true });
  fs.writeFileSync(
    file,
    `${JSON.stringify(
      {
        paperboat: 1,
        station,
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
      },
      null,
      2,
    )}\n`,
  );
  if (at !== undefined) fs.utimesSync(file, at, at);
  return file;
}

/** A stand-in `paperboat` that lists the hubs given and answers nothing else: where the page server learns of them. */
export function hubCli(tmp: string, hubs: { id: string; name: string; path: string }[]): string {
  const cli = path.join(tmp, "paperboat");
  fs.writeFileSync(
    cli,
    `#!/bin/sh
case "$*" in
  "hub list --json") echo '${JSON.stringify(hubs)}' ;;
  "settings --json") echo '{}' ;;
  "app list") echo '[]' ;;
  *) exit 1 ;;
esac
`,
    { mode: 0o755 },
  );
  return cli;
}

/** The page server with no folder: a window opened with nothing (`simplicial`, no argument). */
export const spawnBareServer = (web: number, cwd: string, env: NodeJS.ProcessEnv) =>
  spawn(ENGINE, ["web", "start", "--port", String(web), "--host", "127.0.0.1"], { cwd, env, stdio: "ignore" });

/** Ends `child` (SIGTERM, SIGKILL after 5 s) and waits for it. */
export async function stop(child: ChildProcess | undefined) {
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
}

/** Whether something accepts a connection on `target` now: a host that is still alive. */
export const listening = (target: number) =>
  new Promise<boolean>((done) => {
    const socket = net.connect(target, "localhost");
    socket.once("connect", () => {
      socket.destroy();
      done(true);
    });
    socket.once("error", () => done(false));
  });

/** The browser, headless, with Playwright; the Flatpak's gets the test's folder. */
export async function launchBrowser(tmp: string): Promise<Browser> {
  const found = browser();
  assert.ok(found);
  if (path.basename(found[0]) === "flatpak") {
    const launcher = path.join(tmp, "chromium-launcher");
    fs.writeFileSync(
      launcher,
      `#!/bin/sh\nexec xvfb-run -a dbus-run-session -- "${found[0]}" run --filesystem=${tmp} org.chromium.Chromium "$@"\n`,
      { mode: 0o755 },
    );
    return chromium.launch({ executablePath: launcher });
  }
  return chromium.launch({ executablePath: found[0], args: found[1] });
}

/** The services a test has: the stations it started, the page server, the browser; `end` stops what is still up. */
export class Services {
  readonly children: ChildProcess[] = [];
  readonly hostPorts = new Set<number>();
  chrome?: Browser;
  context?: BrowserContext;

  /** The environment: a Paperboat home and a runtime dir (the records of its stations, #97) in the test's folder, so the
   *  stations the page lists and `end` stops are this test's own, never another test's running beside it; the test
   *  station as every package's host, the stand-in CLI. */
  env(tmp: string, cli?: string, more: NodeJS.ProcessEnv = {}) {
    return testEnv(tmp, {
      PAPERBOAT_RUNTIME_DIR: path.join(tmp, "run"),
      PAPERBOAT_STATION: HOST,
      ...(cli ? { PAPERBOAT_BIN: cli } : {}),
      ...more,
    });
  }
  async scratchpad(folder: string, env: NodeJS.ProcessEnv) {
    const at = await port();
    this.children.push(spawnStation(at, folder, env));
    return at;
  }
  async server(folder: string | undefined, env: NodeJS.ProcessEnv) {
    const at = await port();
    this.children.push(folder === undefined ? spawnBareServer(at, ROOT, env) : spawnServer(at, folder, env));
    await waitForServer(at);
    return at;
  }
  async open(tmp: string, o: Parameters<Browser["newContext"]>[0] = { viewport: { width: 1400, height: 900 } }) {
    this.chrome ??= await launchBrowser(tmp);
    this.context = await this.chrome.newContext(o);
    return this.context;
  }
  /** Every host the page server started (by their ports, found through its listing of running stations), then the rest. */
  async end(base?: string, env?: NodeJS.ProcessEnv, cwd?: string) {
    await this.context?.close().catch(() => {});
    await this.chrome?.close().catch(() => {});
    if (base) {
      try {
        const running = (await (
          await fetch(`${base}/__paperboat/stations`, { headers: { "X-Paperboat-Page": "1" } })
        ).json()) as {
          port: number;
          engine: string;
        }[];
        for (const r of running) if (r.engine !== "scratchpad") this.hostPorts.add(r.port);
      } catch {
        /* the server may be gone already */
      }
    }
    for (const at of this.hostPorts)
      try {
        execFileSync(ENGINE, ["stop", String(at)], { cwd, env, stdio: "ignore" });
      } catch {
        /* a host that already ended needs no stop */
      }
    for (const child of this.children) await stop(child);
  }
}

export { waitFor };
