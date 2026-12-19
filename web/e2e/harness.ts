// The e2e tests' harness: the real engine (the scratchpad station and the page server, from engine/build) and the
// built page (web/dist) in a headless Chromium, driven over CDP. `missing` says why a test is skipped: build the
// engine and the page, and have chromium on PATH, Chrome or Chromium in macOS's Applications, the Flatpak
// org.chromium.Chromium, or CHROME=<binary>.
import assert from "node:assert/strict";
import { type ChildProcess, spawn, spawnSync } from "node:child_process";
import fs from "node:fs";
import net from "node:net";
import os from "node:os";
import path from "node:path";
import { findBrowser } from "./browser.ts";
import { platformModifiers } from "./shortcuts.ts";

// The page server's own scratchpad (51301) would outlive the test (#71): the tests start their own stations.
process.env.PAPERBOAT_NO_SCRATCHPAD = "1";

export const ROOT = path.resolve(import.meta.dirname, "../..");
// every e2e: a station's runtime starts paperboatd (and its podman) when none runs, so a sandbox's own, never the
// user's; refused outside one (`npm run e2e` runs in one: scripts/sandbox.sh --)
if (spawnSync(path.join(ROOT, "scripts/sandbox.sh"), ["--check"], { stdio: "inherit" }).status !== 0)
  throw new Error("web/e2e: not in a sandbox: npm run e2e");
export const BUILD = process.env.SIMPLICIAL_BUILD ?? path.join(ROOT, "engine/build"); // another checkout's, say
export const ENGINE = path.join(BUILD, "tools/simplicial-engine");
export const STATION = path.join(BUILD, "scratchpad/paperboat-scratchpad");
export const PAGE = path.join(ROOT, "web/dist/index.html");
/** The browser's command, and whether it is the Flatpak: browser.ts. */
export const browser = () => findBrowser();
export const missing =
  !fs.existsSync(ENGINE) || !fs.existsSync(STATION)
    ? "no engine build (cmake --build engine/build)"
    : !fs.existsSync(PAGE)
      ? "no page build (npm run build)"
      : !browser()
        ? "no Chromium"
        : false;

export const sleep = (ms: number) => new Promise((r) => setTimeout(r, ms));
/** Waits until `check` holds (a file written, a server answering), asking every `every` ms; fails after `ms`, naming
 *  `what`. A check that throws is "not yet". */
export async function waitFor(what: string, check: () => boolean | Promise<boolean>, ms = 10_000, every = 100) {
  const holds = async () => {
    try {
      return await check();
    } catch {
      return false;
    }
  };
  for (const end = Date.now() + ms; Date.now() < end; await sleep(every)) if (await holds()) return;
  assert.fail(`waited ${ms / 1000} s for ${what}`);
}
/** The longest a browser call may take (a page's navigation, an evaluation): past it the call fails. */
export const CMD_MS = 30_000;

type Reply = { result?: { result?: { value?: unknown }; exceptionDetails?: unknown } };
/**
 * The DevTools calls in flight over `send`: each gets its answer (`receive`, true when it was one), or fails, naming
 * the call, when the browser closes the connection or doesn't answer in `ms` (an evaluated promise that never settles).
 * Never a test that waits for ever: its finally then stops the station, the server and the browser.
 */
export function cdpCalls(send: (message: string) => void, ms = CMD_MS) {
  let n = 0;
  const waiting = new Map<number, { done: (m: Reply) => void; fail: (e: Error) => void }>();
  const cmd = (method: string, params: object = {}) =>
    new Promise<Reply>((done, fail) => {
      const id = ++n;
      const timer = setTimeout(() => {
        waiting.delete(id);
        fail(new Error(`${method} got no answer in ${ms / 1000} s: ${JSON.stringify(params).slice(0, 200)}`));
      }, ms);
      waiting.set(id, {
        done: (m) => {
          clearTimeout(timer);
          done(m);
        },
        fail: (e) => {
          clearTimeout(timer);
          fail(e);
        },
      });
      send(JSON.stringify({ id, method, params }));
    });
  return {
    cmd,
    receive: (m: { id?: number } & Reply) => {
      const w = m.id ? waiting.get(m.id) : undefined;
      if (!w) return false;
      waiting.delete(m.id!);
      w.done(m);
      return true;
    },
    /** `how`: what is known of why (how the browser's process ended, what it said), after the message. */
    closed: (how = "") => {
      for (const [id, w] of waiting) {
        waiting.delete(id);
        w.fail(new Error(`the browser closed its connection${how}`));
      }
    },
  };
}
// 20000-29999: below Linux's ephemeral range (32768-60999), where a port may be an outgoing connection's and a server
// then can't bind it, and clear of Paperboat's own (the page server's 30471, stations' 51301-51399, Squero's 592xx):
// `web start` frees its port first, which would stop a running page server there. A hundred for each test file's
// process, so that two running side by side don't give out the same one before either listens on it.
const PORTS = 20000 + (process.pid % 100) * 100;
let given = 0;
const free = (p: number) =>
  new Promise<boolean>((ok) => {
    const s = net
      .createServer()
      .once("error", () => ok(false))
      .listen(p, "127.0.0.1", () => s.close(() => ok(true)));
  });
/** A port for a station or a page server: nothing listens on it, and no test was given it. On one that is taken the
 *  engine exits, and the test would talk to whatever is there, another test's station say. */
export async function port() {
  for (let i = 0; i < 100; i++) {
    const p = PORTS + (given++ % 100);
    if (await free(p)) return p;
  }
  assert.fail(`no free port on ${PORTS}-${PORTS + 99}`);
}

// each browser spawnBrowser started: what it said on stderr, for connect to tell why it didn't start, and the port its
// DevTools took (0: not yet)
const browsers = new Map<ChildProcess, { said: () => string; port: () => number }>();
/** Keeps what a browser said and where its DevTools are, for browserEnd and connect to tell what became of it. */
export const knowBrowser = (child: ChildProcess, said: () => string, port = () => 0) =>
  void browsers.set(child, { said, port });

// what a browser's message carries of its stderr: the first words (where a FATAL line is) and the last (the end of a
// stack dump), when it said more than both
const SAID_HEAD = 2000;
const SAID_TAIL = 2000;

/** How a process ended, for a message: its exit code, or the signal that killed it. A Chromium that aborts (on "Socket
 *  path too long", say) has no exit code: Node reports `signalCode` and `exitCode` is `null`. */
export function howEnded(k: ChildProcess) {
  if (k.signalCode !== null) return ` (it was killed by ${k.signalCode})`;
  return k.exitCode !== null ? ` (it exited with ${k.exitCode})` : "";
}

/** How the browser `child` ended, and the last it said on stderr, for the message of a call it left
 *  unanswered; it waits a moment for the process to end, as its connection closes first. Nothing for a browser it
 *  doesn't know. */
export async function browserEnd(child: ChildProcess, wait = 1500) {
  const b = browsers.get(child);
  if (!b) return "";
  await exited(child, wait);
  const said = b.said().trim();
  return `${howEnded(child) || " (its process is still running)"}${said ? `. It said:\n${said}` : ""}`;
}

/** The page of a browser `spawnBrowser` started, over CDP: evaluate, wait for, type, press. */
export async function connect(child: ChildProcess) {
  const b = browsers.get(child);
  assert.ok(b, "not a browser spawnBrowser started");
  let url = "";
  for (let i = 0; i < 240 && !url; i++) {
    // a minute: a loaded machine starts Chromium slowly
    await sleep(250);
    // a browser that has already ended won't come up: say what it said (a FATAL line, say "Socket path too long" when
    // the sandbox's real path is long: the sandbox then needs a shorter one), not only that it didn't start
    if (ended(child)) break;
    if (!b.port()) continue;
    try {
      url =
        (
          (await (await fetch(`http://127.0.0.1:${b.port()}/json`)).json()) as {
            type: string;
            webSocketDebuggerUrl: string;
          }[]
        ).find((t) => t.type === "page")?.webSocketDebuggerUrl ?? "";
    } catch {
      /* not up yet */
    }
  }
  if (!url) {
    const said = b.said().trim();
    assert.fail(`the browser didn't start${howEnded(child)}${said ? `. It said:\n${said}` : ""}`);
  }
  const ws = new WebSocket(url);
  await new Promise((r, j) => {
    ws.onopen = r;
    ws.onerror = j;
  });
  const errors: string[] = [];
  const calls = cdpCalls((m) => ws.send(m));
  ws.onmessage = (e) => {
    const m = JSON.parse(String(e.data));
    if (!calls.receive(m) && m.method === "Runtime.exceptionThrown")
      errors.push(m.params.exceptionDetails.exception?.description ?? m.params.exceptionDetails.text);
  };
  // a browser that went away says how it did (a killed one, an OOM kill, no exit code: #241), once its process has ended
  ws.onclose = () => void browserEnd(child).then((how) => calls.closed(how));
  const cmd = calls.cmd;
  // what the page says when a wait fails: an open dialog's words first (they come late in the page's text), then the
  // page's own
  const SAYS = `(() => {
    const text = (e) => (e?.innerText ?? "").replace(/\\s+/g, " ").trim();
    const open = [...document.querySelectorAll('[role="dialog"], [role="alertdialog"], dialog[open]')].map(text).filter(Boolean);
    return (open.length ? "the open dialog says: " + open.join(" | ").slice(0, 300) + "; " : "") +
      "the page says: " + text(document.body).slice(0, 400);
  })()`;
  const run = async <T>(expr: string): Promise<T> => {
    const r = await cmd("Runtime.evaluate", { expression: expr, awaitPromise: true, returnByValue: true });
    assert.equal(r.result?.exceptionDetails, undefined, `${expr}: ${JSON.stringify(r.result?.exceptionDetails)}`);
    return r.result?.result?.value as T;
  };
  const until = async (what: string, expr: string, ms = 20000) => {
    // a check that throws is "not yet": right after a navigation the new document may have no body
    for (const end = Date.now() + ms; Date.now() < end; await sleep(150))
      if (await run<boolean>(`!!(${expr})`).catch(() => false)) return;
    assert.fail(`waited for ${what}; ${await run<string>(SAYS).catch((e) => String(e))}`);
  };
  /** Click the first element matching `sel` whose text starts with `text`. */
  const click = (sel: string, text = "") =>
    run<boolean>(
      `(() => { const e = [...document.querySelectorAll(${JSON.stringify(sel)})].find((x) => x.textContent.trim().startsWith(${JSON.stringify(text)})); e?.click(); return !!e; })()`,
    ).then((ok) => assert.ok(ok, `no ${sel} ${text}`));
  const key = async (key: string, code: string, vk: number, modifiers = 0) => {
    for (const type of ["keyDown", "keyUp"])
      await cmd("Input.dispatchKeyEvent", {
        type,
        key,
        code,
        windowsVirtualKeyCode: vk,
        modifiers: platformModifiers(modifiers),
      });
  };
  /** Where `expr`'s element is, `fx` and `fy` of the way across it, once it holds still (a notch glides to its new room
   *  after a page slides, say: a person clicks where a thing is, not where it was); null when there's nothing. */
  const still = async (expr: string, fx = 0.5, fy = 0.5) => {
    const where = () =>
      run<[number, number] | null>(
        `(() => { const b = (${expr})?.getBoundingClientRect(); return b ? [b.x + b.width * ${fx}, b.y + b.height * ${fy}] : null; })()`,
      );
    let at = await where();
    for (let i = 0; i < 30 && at; i++) {
      await sleep(100);
      const now = await where();
      if (now && now[0] === at[0] && now[1] === at[1]) break;
      at = now;
    }
    return at;
  };
  /** Press the element `expr` finds with the mouse, as a person does (at its middle, real pointer events): `count` 2 double-clicks. */
  const mouse = async (expr: string, count = 1) => {
    const at = await still(expr);
    assert.ok(at, `nothing at ${expr}`);
    await cmd("Input.dispatchMouseEvent", { type: "mouseMoved", x: at[0], y: at[1] });
    for (let i = 1; i <= count; i++) {
      for (const type of ["mousePressed", "mouseReleased"])
        await cmd("Input.dispatchMouseEvent", { type, x: at[0], y: at[1], button: "left", clickCount: i });
    }
  };
  /** Waits until nothing on the page moves: two frames for a change to begin, then every animation and transition
   *  with an end (a slide, a fade, a drawer) has ended. A spinner, which never ends, doesn't count. */
  const settled = async (ms = 10_000) => {
    await run(`new Promise((r) => requestAnimationFrame(() => requestAnimationFrame(r)))`);
    await until(
      "the page to stop moving",
      `!document.getAnimations().some((a) => a.playState === "running" && a.effect?.getComputedTiming().endTime !== Infinity)`,
      ms,
    );
  };
  await cmd("Runtime.enable");
  await cmd("Page.enable");
  await cmd("Emulation.setDeviceMetricsOverride", { width: 1440, height: 900, deviceScaleFactor: 1, mobile: false });
  return { cmd, run, until, settled, click, mouse, still, key, errors, close: () => ws.close() };
}

/** Picks `item` in the kit Select labelled `label` (the first in `within`), as a person does: its well, then the menu's item. */
export async function choose(
  page: Awaited<ReturnType<typeof connect>>,
  label: string,
  item: string,
  within = "document",
) {
  await page.mouse(`${within}.querySelector('button.select[aria-label="${label}"]')`);
  await page.until(`${label}'s menu`, `document.querySelector(".select-menu")`);
  await page.mouse(
    `[...document.querySelectorAll(".select-menu .menu-item")].find((i) => i.firstElementChild.textContent.trim() === ${JSON.stringify(item)})`,
  );
  await page.until(`${label}'s menu closed`, `!document.querySelector(".select-menu")`);
}

// ---- A test's own app: its folder, station, page server and browser, and their end ----

/** A folder of the test's own (under SIMPLICIAL_E2E_TMP when set), named after it. */
export const tempDir = (tag: string) =>
  fs.mkdtempSync(path.join(process.env.SIMPLICIAL_E2E_TMP ?? os.tmpdir(), `simplicial-e2e-${tag}-`));

/** The environment of a test's processes: a Paperboat home in its folder, this checkout, and no CLI (`/bin/false`)
 *  unless `more` names one. */
export const testEnv = (tmp: string, more: NodeJS.ProcessEnv = {}): NodeJS.ProcessEnv => ({
  ...process.env,
  PAPERBOAT_HOME: path.join(tmp, "home"),
  PAPERBOAT_ROOT: ROOT,
  PAPERBOAT_BIN: "/bin/false",
  ...more,
});

/** A stand-in `paperboat` for PAPERBOAT_BIN whose `toolkit list --json` lists `toolkits` as optional ones: where the
 *  engine learns of them. It refuses everything else. */
export const listingPaperboat = (tmp: string, toolkits: string[]): string => {
  const file = path.join(tmp, "listing-paperboat");
  const list = [{ name: "base", kind: "base" }, ...toolkits.map((name) => ({ name, kind: "optional" }))];
  const json = JSON.stringify(list.map((t) => ({ ...t, commits: {} })));
  fs.writeFileSync(file, `#!/bin/sh\n[ "$*" = "toolkit list --json" ] || exit 1\necho '${json}'\n`, { mode: 0o755 });
  return file;
};

/** A station (the scratchpad unless `bin`) on `port`, in `folder`. */
export const spawnStation = (
  port: number,
  folder: string,
  env: NodeJS.ProcessEnv,
  bin = STATION,
  args: string[] = [],
) => spawn(bin, ["--port", String(port), ...args], { cwd: folder, env, stdio: "ignore" });

/** A page server (`simplicial-engine web start`) on `port`, on `folder`. */
export const spawnServer = (port: number, folder: string, env: NodeJS.ProcessEnv) =>
  spawn(ENGINE, ["web", "start", "--port", String(port), "--host", "127.0.0.1", "--folder", folder], {
    cwd: folder,
    env,
    stdio: "ignore",
  });

/** A headless browser, its profile in `tmp/profile`. Its DevTools take a free port themselves and write it there (given
 *  a taken one, Chromium listens on IPv6 alone, where `connect` doesn't look). The Flatpak's sandbox is given `tmp`. */
export function spawnBrowser(tmp: string) {
  const profile = path.join(tmp, "profile");
  const found = browser();
  assert.ok(found, "no Chromium");
  const [bin, pre] = found;
  const flatpak = path.basename(bin) === "flatpak" ? [`--filesystem=${tmp}`] : [];
  const child = spawn(
    bin,
    [
      ...pre.slice(0, 1),
      ...flatpak,
      ...pre.slice(1),
      "--headless=new",
      // no GPU: WebGL is SwiftShader's, asked for by name (a newer Chrome no longer falls back to it by itself). macOS's
      // headless Chrome has none with --disable-gpu, so there the software GL draws the page too (#373)
      "--enable-unsafe-swiftshader",
      ...(process.platform === "darwin" ? ["--use-angle=swiftshader"] : ["--disable-gpu"]),
      ...(process.env.CI ? ["--no-sandbox"] : []),
      "--remote-debugging-port=0",
      `--user-data-dir=${profile}`,
      "--no-first-run",
      // macOS: Chrome's cookies are sealed with a key from the login keychain, which the sandbox's HOME hasn't got, so
      // every http page waited for it; a mock keychain instead
      ...(process.platform === "darwin" ? ["--use-mock-keychain"] : []),
      "about:blank",
    ],
    // stderr is kept (not ignored): Chromium says why it can't start there, e.g. "Socket path too long"
    { stdio: ["ignore", "ignore", "pipe"] },
  );
  // the first words are kept as well as the last: the FATAL line is the first of a long stack dump
  let first = "";
  let last = "";
  let all = 0;
  child.stderr?.on("data", (d) => {
    all += String(d).length;
    if (first.length < SAID_HEAD + SAID_TAIL) first = (first + d).slice(0, SAID_HEAD + SAID_TAIL);
    last = (last + d).slice(-SAID_TAIL);
  });
  const active = path.join(profile, "DevToolsActivePort"); // the port, then the browser's path
  knowBrowser(
    child,
    () => (all <= SAID_HEAD + SAID_TAIL ? first : `${first.slice(0, SAID_HEAD)}\n[...]\n${last}`),
    () => (fs.existsSync(active) ? Number(/^(\d+)\n/.exec(fs.readFileSync(active, "utf8"))?.[1] ?? 0) : 0),
  );
  return child;
}

/** Waits until the page server on `port` answers, or fails after `ms`. */
export const waitForServer = (port: number, ms = 20_000) =>
  waitFor(`the page server on ${port}`, () => fetch(`http://127.0.0.1:${port}/`).then(() => true), ms, 250);

const ended = (k: ChildProcess) => k.exitCode !== null || k.signalCode !== null;
/** Resolves when `k` has ended, or after `ms`, whichever is first. */
export const exited = (k: ChildProcess, ms = 5000) =>
  ended(k) ? Promise.resolve() : Promise.race([new Promise((r) => k.once("exit", r)), sleep(ms)]);

/**
 * Closes the browser (over DevTools), stops `kids` by their pids and waits for them to end: SIGTERM, and SIGKILL for
 * one still there after 5 s. Never fails: it runs in a test's `finally`.
 */
export async function stopAll(kids: ChildProcess[], page?: Page) {
  await Promise.race([page?.cmd("Browser.close").catch(() => {}), sleep(2000)]);
  page?.close();
  for (const k of kids) if (!ended(k)) k.kill();
  await Promise.all(kids.map((k) => exited(k)));
  for (const k of kids) if (!ended(k)) k.kill("SIGKILL");
  await Promise.all(kids.map((k) => exited(k, 2000)));
}

/** Deletes a test's folder. A loaded machine's Chromium may still be writing its profile: it retries, and never fails
 *  a test that passed (it says what it left). */
export function removeTemp(tmp: string) {
  try {
    fs.rmSync(tmp, { recursive: true, force: true, maxRetries: 10, retryDelay: 200 });
  } catch (e) {
    console.error(`left ${tmp}: ${e}`);
  }
}

export type Page = Awaited<ReturnType<typeof connect>>;

/** A test's app: the browser's page, the ports, the processes, and `stop`. */
export type App = Awaited<ReturnType<typeof startApp>>;

/**
 * The app as a test drives it: a station (the scratchpad, or `station.bin` with `station.args`; none with
 * `station: false`) and the page server on `folder`, both in `env` (`testEnv(tmp)` by default; the server in
 * `serverEnv` when given), and a browser on about:blank once the server answers. The page is not opened: the test
 * navigates to `app.url(...)`.
 * `stop()` ends them all and deletes `tmp`; a failed start does too. `end()` only ends them, for a test that looks at
 * what they left.
 */
export async function startApp(
  tmp: string,
  o: {
    folder: string;
    env?: NodeJS.ProcessEnv;
    serverEnv?: NodeJS.ProcessEnv;
    station?: false | { bin?: string; args?: string[] };
  },
) {
  const env = o.env ?? testEnv(tmp);
  const [station, web] = [await port(), await port()];
  const kids: ChildProcess[] = [];
  if (o.station !== false) kids.push(spawnStation(station, o.folder, env, o.station?.bin, o.station?.args));
  kids.push(spawnServer(web, o.folder, o.serverEnv ?? env));
  const chromium = spawnBrowser(tmp);
  kids.push(chromium);
  let page: Page | undefined;
  let ending: Promise<void> | undefined;
  /** Ends the browser, the station and the server (once), and leaves the folder as they left it. */
  const end = () => {
    ending ??= stopAll(kids, page).then(() =>
      // a station stopped leaves its record (simplicial#97)
      fs.rmSync(path.join(env.PAPERBOAT_RUNTIME_DIR ?? "/tmp/paperboat-runtime", `station-${station}.json`), {
        force: true,
      }),
    );
    return ending;
  };
  const stop = async () => {
    await end();
    removeTemp(tmp);
  };
  try {
    page = await connect(chromium);
    await waitForServer(web);
  } catch (e) {
    await stop();
    throw e;
  }
  const base = `http://127.0.0.1:${web}`;
  const ready = page;
  return {
    page: ready,
    env,
    kids,
    /** The ports: the station's, the page server's. */
    station,
    web,
    base,
    /** The page on the test's station, opening `open` (a file in the folder) when given. */
    url: (open?: string) => `${base}/?station=ws://localhost:${station}${open ? `&open=:${open}` : ""}`,
    /** With SIMPLICIAL_E2E_SHOTS=<folder>, a screenshot of the page there as `<name>.png`. */
    shot: (name: string) => shot(ready, name),
    end,
    stop,
  };
}

/** With SIMPLICIAL_E2E_SHOTS=<folder>, a screenshot of `page` there as `<name>.png`; else nothing. */
export async function shot(page: Page, name: string) {
  const shots = process.env.SIMPLICIAL_E2E_SHOTS;
  if (!shots) return;
  const { result } = (await page.cmd("Page.captureScreenshot", { format: "png" })) as { result?: { data?: string } };
  fs.mkdirSync(shots, { recursive: true });
  fs.writeFileSync(path.join(shots, `${name}.png`), Buffer.from(result?.data ?? "", "base64"));
}
