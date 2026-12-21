// A synthetic shared gateway exercises package discovery, exact-digest starts, the existing open surfaces and a PSF
// saved against the previous digest. The gateway rows and host handshake are fixtures; no operator station list or
// external service is involved.
import assert from "node:assert/strict";
import { execFileSync } from "node:child_process";
import { createHash } from "node:crypto";
import fs from "node:fs";
import path from "node:path";
import { test } from "node:test";
import { chromium } from "playwright-core";
import type { BlockDef, ClientMsg, StationFlow } from "../src/protocol.ts";
import {
  browser,
  missing,
  port,
  removeTemp,
  spawnServer,
  tempDir,
  testEnv,
  waitFor,
  waitForServer,
} from "./harness.ts";
import { shortcut } from "./shortcuts.ts";

const hubId = "synthetic-stations";
const packagePath = "packages/motor.pst";
const packagePort = 51302;
const digest = (value: string) => value.repeat(64);
const deferred = () => {
  let resolve!: () => void;
  const promise = new Promise<void>((done) => {
    resolve = done;
  });
  return { promise, resolve };
};

const constant: BlockDef = {
  type: "constant",
  label: "Constant",
  kind: "source",
  inputs: [],
  outputs: [{ id: "out", type: "signal" }],
  params: [{ id: "value", type: "number", default: 0 }],
};

test("shared exports appear in Ctrl K, Files and Open .pst, and a previous PSF digest reaches the changed-package notice", {
  skip: missing,
  timeout: 180_000,
}, async () => {
  const tmp = tempDir("shared-station-exports");
  const hub = path.join(tmp, "hub");
  fs.mkdirSync(hub, { recursive: true });
  const cli = path.join(tmp, "paperboat");
  const hubs = JSON.stringify([{ id: hubId, name: "Synthetic hub", path: hub }]);
  fs.writeFileSync(
    cli,
    `#!/bin/sh
case "$*" in
  "hub list --json") echo '${hubs}' ;;
  "settings --json") echo '{}' ;;
  "app list") echo '[]' ;;
  *) exit 1 ;;
esac
`,
    { mode: 0o755 },
  );

  const web = await port();
  let currentDigest = digest("a");
  let activeDigest = "";
  let fileListings = 0;
  const listedStations: number[] = [];
  const liveRoutes: string[] = [];
  const starts: { hub?: string; path?: string; sha256?: string; pageHeader?: string }[] = [];
  let flow: StationFlow = {
    paperboat: 1,
    station: { name: "motor", version: "1", sha256: digest("a"), path: "../packages/motor.pst" },
    flow: { nodes: [], edges: [] },
  };
  const liveStationSaves: StationFlow["station"][] = [];
  const env = testEnv(tmp, { PAPERBOAT_BIN: cli, PAPERBOAT_GATEWAY_TOKEN: "synthetic-gateway-token" });
  const server = spawnServer(web, hub, env);
  const address = `http://127.0.0.1:${web}`;
  let chrome: Awaited<ReturnType<typeof chromium.launch>> | undefined;
  let context: Awaited<ReturnType<Awaited<ReturnType<typeof chromium.launch>>["newContext"]>> | undefined;
  try {
    await waitForServer(web);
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
    context = await chrome.newContext({
      extraHTTPHeaders: {
        "X-Paperboat-Gateway": "synthetic-gateway-token",
        "X-Paperboat-Hub-Id": hubId,
        "X-Paperboat-Hub-Name": "Synthetic hub",
        "X-Paperboat-Session-Id": "synthetic-session",
        "X-Paperboat-Person-Id": "synthetic-person",
        "X-Paperboat-Person-Name": "Synthetic person",
        "X-Paperboat-Station": "51301",
      },
      viewport: { width: 1400, height: 900 },
    });
    let routedStation = 51301;
    await context.route("**/*", async (route) => {
      const request = route.request();
      const url = new URL(request.url());
      if (request.resourceType() === "document" && url.pathname === "/") {
        const station = url.searchParams.get("station");
        const port = station ? Number(/\/ws\/station\/(\d+)/.exec(station)?.[1] ?? 0) : 0;
        routedStation = port || 51301;
      }
      const requestHeaders: Record<string, string> = {
        ...request.headers(),
        "x-paperboat-station": String(routedStation),
      };
      if (url.pathname.endsWith("/__paperboat/hub/files")) {
        fileListings++;
        return route.fulfill({
          contentType: "application/json",
          body: JSON.stringify([
            { path: packagePath, kind: "file", station: { name: "motor", version: "1", sha256: currentDigest } },
            { path: "flows/rebuild.psf", kind: "file", station: { ...flow.station } },
          ]),
        });
      }
      if (url.pathname.endsWith("/__paperboat/hub/file"))
        return route.fulfill({ contentType: "text/plain; charset=utf-8", body: JSON.stringify(flow) });
      if (url.pathname.endsWith("/__paperboat/hub/live")) {
        const body = JSON.parse(request.postData() ?? "{}") as { route?: string; station?: unknown };
        liveRoutes.push(body.route ?? "");
        if (body.route === "join")
          return route.fulfill({
            contentType: "application/json",
            body: JSON.stringify({
              session: "synthetic-live-session",
              epoch: 1,
              version: 0,
              saved: true,
              text: JSON.stringify({ flow: flow.flow, variables: flow.variables ?? [] }),
              windows: 1,
            }),
          });
        if (body.route === "here")
          return route.fulfill({
            contentType: "application/json",
            body: JSON.stringify({ version: 0, windows: 1 }),
          });
        if (body.route === "save") {
          if (body.station && typeof body.station === "object") {
            const station = body.station as StationFlow["station"];
            liveStationSaves.push(station);
            flow = { ...flow, station };
          }
          return route.fulfill({ contentType: "application/json", body: JSON.stringify({ saved: true }) });
        }
        if (body.route === "leave")
          return route.fulfill({ contentType: "application/json", body: JSON.stringify({ saved: true }) });
        return route.fulfill({ status: 400, body: "unsupported live route" });
      }
      if (url.pathname.endsWith("/__paperboat/stations")) {
        listedStations.push(routedStation);
        if (routedStation !== packagePort || !activeDigest)
          return route.fulfill({ status: 404, body: "no station list" });
        return route.fulfill({
          contentType: "application/json",
          body: JSON.stringify([
            { engine: "motor", port: packagePort, path: packagePath, version: "1", sha256: activeDigest },
          ]),
        });
      }
      if (url.pathname.endsWith("/__paperboat/station/start")) {
        const requested = {
          hub: url.searchParams.get("hub") ?? undefined,
          path: url.searchParams.get("path") ?? undefined,
          sha256: url.searchParams.get("sha256") ?? undefined,
          pageHeader: requestHeaders["x-paperboat-page"],
        };
        starts.push(requested);
        if (requested.sha256 !== currentDigest) return route.fulfill({ status: 409, body: "package changed" });
        activeDigest = requested.sha256;
        return route.fulfill({ contentType: "application/json", body: JSON.stringify({ port: packagePort }) });
      }
      await route.continue({ headers: requestHeaders });
    });
    const page = await context.newPage();
    const requestUrls: string[] = [];
    page.on("request", (request) => requestUrls.push(request.url()));
    const stationNavigation = () =>
      page.waitForURL((url) => url.searchParams.has("start"), { waitUntil: "domcontentloaded" });
    await page.routeWebSocket("**/ws/station/*", (socket) => {
      const port = Number(/\/ws\/station\/(\d+)/.exec(new URL(socket.url()).pathname)?.[1] ?? 0);
      const engine = port === 51301 ? "scratchpad" : "motor";
      for (const message of [
        { type: "hello", protocol: "paperboat/0", engine, station: { visible: false }, workspace: true },
        { type: "catalog", blocks: [], objects: [], connectors: {} },
        { type: "scene", entities: [] },
        { type: "graph.load", graph: { nodes: [], edges: [] } },
        { type: "variables.load", variables: [] },
      ])
        socket.send(JSON.stringify(message));
    });

    await page.goto(address);
    await page.waitForFunction(() => document.title.includes("scratchpad"));

    // Ctrl K keeps the hello-confirmed scratchpad when the older station catalogue is absent. A package
    // replacement after the search list loads is re-read before start, and the request pins the new digest.
    await page.keyboard.press(shortcut("k"));
    const search = page.locator(".search-box input");
    await search.fill("scratchpad");
    await page.getByRole("option", { name: /Station: scratchpad/ }).waitFor();
    await search.fill("motor");
    await page
      .getByRole("option", { name: /Station: motor 1/ })
      .waitFor({ timeout: 10_000 })
      .catch(async (error: unknown) => {
        throw new Error(
          `the visible package was not searchable after ${fileListings} hub listings (${JSON.stringify(await page.evaluate(() => document.documentElement.dataset))}, ${page.url()}, ${JSON.stringify(requestUrls.filter((url) => url.includes("hub/files")))}): ${await page.locator("body").textContent()}`,
          {
            cause: error,
          },
        );
      });
    currentDigest = digest("b");
    const commandSwitch = stationNavigation();
    await page.getByRole("option", { name: /Station: motor 1/ }).click();
    await commandSwitch;
    await page.waitForFunction(() => document.title.includes("motor"));
    await page
      .waitForFunction(() => !new URLSearchParams(location.search).has("start"), { timeout: 5000 })
      .catch(async (error: unknown) => {
        throw new Error(
          `the package start left a stale URL: ${page.url()} ${JSON.stringify(await page.evaluate(() => document.documentElement.dataset))}, ${JSON.stringify(starts)}, station lists ${JSON.stringify(listedStations)}`,
          { cause: error },
        );
      });
    assert.deepEqual(starts[0], { hub: hubId, path: packagePath, sha256: digest("b"), pageHeader: "1" });

    // Files uses the existing changed-station notice and Switch action when the export changes again.
    currentDigest = digest("c");
    await page.locator(".ws-well").click();
    const packageRow = page.locator(".hub-fly .file-row").filter({ hasText: "motor.pst" });
    await packageRow.waitFor();
    await packageRow.click();
    const switchButton = page.getByRole("button", { name: "Switch", exact: true });
    await switchButton.waitFor();
    const filesSwitch = stationNavigation();
    await switchButton.click();
    await filesSwitch;
    await page.waitForFunction(() => document.title.includes("motor"));
    await page.waitForFunction(() => !new URLSearchParams(location.search).has("start"));
    assert.equal(starts[1]?.sha256, digest("c"));

    // The Station picker exposes a rebuilt visible package even while the old digest is still running.
    currentDigest = digest("d");
    await page.keyboard.press(shortcut("k"));
    await page.locator(".search-box input").fill("Choose a station");
    await page.getByRole("option", { name: /Choose a station/ }).click();
    await page.locator(".stations-window").waitFor();
    const pickerSwitch = stationNavigation();
    await page.locator(".stations-window .stations-row").last().click();
    await pickerSwitch;
    await page.waitForFunction(() => document.title.includes("motor"));
    await page.waitForFunction(() => !new URLSearchParams(location.search).has("start"));
    assert.equal(starts[2]?.sha256, digest("d"));

    // Open .pst uses the regular hub file picker and the same explicit Switch workflow.
    currentDigest = digest("e");
    await page.keyboard.press(shortcut("k"));
    await page.locator(".search-box input").fill("Choose a station");
    await page.getByRole("option", { name: /Choose a station/ }).click();
    await page
      .locator(".stations-window")
      .getByRole("button", { name: /Open \.pst/ })
      .click();
    const picker = page.locator(".open-file");
    await picker.waitFor();
    await picker.locator(".file-row").filter({ hasText: "motor.pst" }).click();
    await picker.getByRole("button", { name: "Open", exact: true }).click();
    const openSwitch = page.getByRole("button", { name: "Switch", exact: true });
    await openSwitch.waitFor();
    const openPstSwitch = stationNavigation();
    await openSwitch.click();
    await openPstSwitch;
    await page.waitForFunction(() => document.title.includes("motor"));
    await page.waitForFunction(() => !new URLSearchParams(location.search).has("start"));
    assert.equal(starts[3]?.sha256, digest("e"));

    // A PSF with the previous hash follows its own path to the rebuilt package and shows the desktop notice.
    currentDigest = digest("f");
    const directFlowSwitch = stationNavigation();
    await page.goto(`${address}/?open=${encodeURIComponent(`${hubId}:flows/rebuild.psf`)}`);
    await directFlowSwitch;
    await page.waitForFunction(() => document.body.textContent?.includes("changed since"), { timeout: 60_000 });
    assert.equal(starts[4]?.sha256, digest("f"));
    await page
      .getByText("Live · saved", { exact: true })
      .waitFor({ timeout: 15_000 })
      .catch(async (error: unknown) => {
        throw new Error(
          `live flow did not join: ${JSON.stringify(liveRoutes)} ${await page.locator("body").textContent()}`,
          {
            cause: error,
          },
        );
      });
    await page.keyboard.press(shortcut("s"));
    await waitFor("live Save writes the rebuilt package reference", () => liveStationSaves.length === 1, 15_000, 100);
    assert.deepEqual(liveStationSaves[0], {
      name: "motor",
      version: "1",
      sha256: digest("f"),
      path: "../packages/motor.pst",
    });
    const savedReferenceSwitch = stationNavigation();
    await page.goto(`${address}/?open=${encodeURIComponent(`${hubId}:flows/rebuild.psf`)}`);
    await savedReferenceSwitch;
    await page.waitForFunction(
      () => document.title.includes("rebuild") && document.body.textContent?.includes("Live · saved"),
      { timeout: 60_000 },
    );
    assert.equal(starts[5]?.sha256, digest("f"));
    assert.doesNotMatch((await page.locator("body").textContent()) ?? "", /changed since/);
    assert.equal(
      starts.every((request) => request.hub === hubId && request.path === packagePath && request.pageHeader === "1"),
      true,
    );
    assert.equal(await page.evaluate(() => new URLSearchParams(location.search).has("start")), false);
  } finally {
    await context?.close();
    await chrome?.close();
    await new Promise<void>((done) => {
      if (server.exitCode !== null || server.signalCode !== null) return done();
      server.once("exit", () => done());
      server.kill();
    });
    removeTemp(tmp);
  }
});

test("Run stays locked through a Files open, station start and target PSF load", {
  skip: missing,
  timeout: 180_000,
}, async () => {
  const tmp = tempDir("shared-station-run-guard");
  const hub = path.join(tmp, "hub");
  fs.mkdirSync(hub, { recursive: true });
  const cli = path.join(tmp, "paperboat");
  const hubs = JSON.stringify([{ id: hubId, name: "Synthetic hub", path: hub }]);
  fs.writeFileSync(
    cli,
    `#!/bin/sh\ncase "$*" in\n  "hub list --json") echo '${hubs}' ;;\n  "settings --json") echo '{}' ;;\n  "app list") echo '[]' ;;\n  *) exit 1 ;;\nesac\n`,
    { mode: 0o755 },
  );

  const web = await port();
  const startGate = deferred();
  const startEntered = deferred();
  const firstFlowGate = deferred();
  const firstFlowEntered = deferred();
  const secondFlowGate = deferred();
  const secondFlowEntered = deferred();
  const flowPath = "flows/tiny.psf";
  const packageSha = digest("a");
  const flow: StationFlow = {
    paperboat: 1,
    station: { name: "motor", version: "1", sha256: packageSha, path: "../packages/motor.pst" },
    flow: { nodes: [{ id: "tiny-value", type: "constant", params: { value: 42 }, pos: [0, 0] }], edges: [] },
    run: { duration: 3, dt: 0.02, solver: "euler" },
  };
  const env = testEnv(tmp, { PAPERBOAT_BIN: cli, PAPERBOAT_GATEWAY_TOKEN: "synthetic-run-guard-token" });
  const server = spawnServer(web, hub, env);
  const address = `http://127.0.0.1:${web}`;
  let chrome: Awaited<ReturnType<typeof chromium.launch>> | undefined;
  let context: Awaited<ReturnType<Awaited<ReturnType<typeof chromium.launch>>["newContext"]>> | undefined;
  try {
    await waitForServer(web);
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
    context = await chrome.newContext({
      extraHTTPHeaders: {
        "X-Paperboat-Gateway": "synthetic-run-guard-token",
        "X-Paperboat-Hub-Id": hubId,
        "X-Paperboat-Hub-Name": "Synthetic hub",
        "X-Paperboat-Session-Id": "synthetic-run-guard-session",
        "X-Paperboat-Person-Id": "synthetic-run-guard-person",
        "X-Paperboat-Person-Name": "Synthetic person",
        "X-Paperboat-Station": "51301",
      },
      viewport: { width: 1400, height: 900 },
    });
    let routedStation = 51301;
    let activeDigest = "";
    let flowReads = 0;
    const starts: { hub?: string; path?: string; sha256?: string }[] = [];
    await context.route("**/*", async (route) => {
      const request = route.request();
      const url = new URL(request.url());
      if (request.resourceType() === "document" && url.pathname === "/") {
        const station = url.searchParams.get("station");
        const port = station ? Number(/\/ws\/station\/(\d+)/.exec(station)?.[1] ?? 0) : 0;
        routedStation = port || 51301;
      }
      if (url.pathname.endsWith("/__paperboat/hub/files"))
        return route.fulfill({
          contentType: "application/json",
          body: JSON.stringify([
            { path: "packages/motor.pst", kind: "file", station: { name: "motor", version: "1", sha256: packageSha } },
            { path: flowPath, kind: "file", station: { name: "motor", version: "1", sha256: packageSha } },
            { path: "flows/broken.psf", kind: "file" },
          ]),
        });
      if (url.pathname.endsWith("/__paperboat/hub/file")) {
        const requestedPath = url.searchParams.get("path");
        if (requestedPath === "flows/broken.psf") return route.fulfill({ status: 500, body: "synthetic read failure" });
        if (requestedPath === flowPath) {
          flowReads++;
          if (flowReads === 1) {
            firstFlowEntered.resolve();
            await firstFlowGate.promise;
          } else if (flowReads === 2) {
            secondFlowEntered.resolve();
            await secondFlowGate.promise;
          }
          return route.fulfill({ contentType: "text/plain; charset=utf-8", body: JSON.stringify(flow) });
        }
      }
      if (url.pathname.endsWith("/__paperboat/stations"))
        return route.fulfill({
          contentType: "application/json",
          body: JSON.stringify([
            { engine: "scratchpad", port: 51301 },
            ...(activeDigest
              ? [{ engine: "motor", port: packagePort, path: "packages/motor.pst", version: "1", sha256: activeDigest }]
              : []),
          ]),
        });
      if (url.pathname.endsWith("/__paperboat/station/start")) {
        const requested = {
          hub: url.searchParams.get("hub") ?? undefined,
          path: url.searchParams.get("path") ?? undefined,
          sha256: url.searchParams.get("sha256") ?? undefined,
        };
        starts.push(requested);
        startEntered.resolve();
        await startGate.promise;
        if (requested.sha256 !== packageSha) return route.fulfill({ status: 409, body: "package changed" });
        activeDigest = requested.sha256;
        return route.fulfill({ contentType: "application/json", body: JSON.stringify({ port: packagePort }) });
      }
      const headers = { ...request.headers(), "x-paperboat-station": String(routedStation) };
      await route.continue({ headers });
    });
    const page = await context.newPage();
    const graphRuns: (Extract<ClientMsg, { type: "graph.run" }> & { stationName: string })[] = [];
    await page.routeWebSocket("**/ws/station/*", (socket) => {
      const port = Number(/\/ws\/station\/(\d+)/.exec(new URL(socket.url()).pathname)?.[1] ?? 0);
      const engine = port === 51301 ? "scratchpad" : "motor";
      const starterId = port === 51301 ? "previous-file" : "station-starter";
      socket.onMessage((data) => {
        const message = JSON.parse(String(data)) as ClientMsg;
        if (message.type === "graph.run") graphRuns.push({ ...message, stationName: engine });
      });
      for (const message of [
        {
          type: "hello",
          protocol: "paperboat/0",
          engine,
          station: { visible: false },
          workspace: true,
          run: { duration: 10 },
        },
        { type: "catalog", blocks: [constant], objects: [], connectors: {} },
        { type: "scene", entities: [] },
        {
          type: "graph.load",
          graph: {
            nodes: [{ id: starterId, type: "constant", params: { value: port === 51301 ? 7 : 1 }, pos: [0, 0] }],
            edges: [],
          },
        },
        { type: "variables.load", variables: [] },
      ])
        socket.send(JSON.stringify(message));
    });

    const pageUrl = address;
    await page.goto(pageUrl);
    await page.waitForFunction(() => document.title.includes("scratchpad"));
    const runButton = page.getByRole("button", { name: "Run", exact: true });
    await runButton.waitFor();
    await waitFor("the previous scratchpad graph is runnable", () => runButton.isEnabled(), 10_000, 50);
    const runControls = page.getByRole("button", { name: "Run controls", exact: true });
    await runControls.click();
    await page.locator(".ws-well").click();
    await page.locator(".hub-fly .file-row").filter({ hasText: "broken.psf" }).click();
    await runButton.waitFor({ state: "visible" });
    await waitFor("failed flow read releases the Run guard", async () => !(await runButton.isDisabled()), 10_000, 50);
    assert.equal(graphRuns.length, 0, "a failed open leaves the previous graph intact and runnable");

    await page.locator(".ws-well").click();
    await page.locator(".hub-fly .file-row").filter({ hasText: "tiny.psf" }).click();
    await firstFlowEntered.promise;
    await waitFor("delayed Files read disables the Run button", () => runButton.isDisabled(), 10_000, 50);
    assert.equal(await runButton.isDisabled(), true);
    await runButton.evaluate((element) => (element as HTMLButtonElement).click());
    await page.keyboard.press(shortcut("r"));
    await page.locator(".menubar .menu-title").filter({ hasText: /^Run$/ }).click();
    const menuRun = page.locator('.menu .menu-item[role="menuitem"]').filter({ hasText: /^Run/ }).first();
    assert.equal(
      await menuRun.getAttribute("aria-disabled"),
      "true",
      "the Run menu command is disabled during the flow read",
    );
    await menuRun.evaluate((element) => (element as HTMLButtonElement).click());
    await page.keyboard.press("Escape");
    assert.equal(graphRuns.length, 0, "click, shortcut and menu command send no graph during the initial read");

    firstFlowGate.resolve();
    const switchButton = page.getByRole("button", { name: "Switch", exact: true });
    await switchButton.waitFor();
    await switchButton.click();
    await waitFor("Switch starts the selected package", () => starts.length === 1, 10_000, 50).catch(
      async (error: unknown) => {
        throw new Error(
          `Switch did not start the package: ${JSON.stringify(starts)} ${await page.locator("body").textContent()}`,
          { cause: error },
        );
      },
    );
    await startEntered.promise;
    await waitFor("delayed station start disables the Run button", () => runButton.isDisabled(), 10_000, 50);
    await runControls.click();
    await page.keyboard.press(shortcut("r"));
    await runButton.evaluate((element) => (element as HTMLButtonElement).click());
    assert.equal(graphRuns.length, 0, "the previous runnable graph cannot run after Switch while station/start waits");

    const stationNavigation = page.waitForURL((url) => url.searchParams.has("start"), {
      waitUntil: "domcontentloaded",
    });
    startGate.resolve();
    await stationNavigation;
    await secondFlowEntered.promise;
    const targetRunButton = page.getByRole("button", { name: "Run", exact: true });
    await page.getByRole("button", { name: "Run controls", exact: true }).click();
    await waitFor(
      "delayed target PSF read disables the new station starter",
      () => targetRunButton.isDisabled(),
      10_000,
      50,
    );
    await targetRunButton.evaluate((element) => (element as HTMLButtonElement).click());
    await page.keyboard.press(shortcut("r"));
    await page.locator(".menubar .menu-title").filter({ hasText: /^Run$/ }).click();
    const targetMenuRun = page.locator('.menu .menu-item[role="menuitem"]').filter({ hasText: /^Run/ }).first();
    assert.equal(
      await targetMenuRun.getAttribute("aria-disabled"),
      "true",
      "the Run menu command is disabled while the requested PSF is loading",
    );
    await targetMenuRun.evaluate((element) => (element as HTMLButtonElement).click());
    await page.keyboard.press("Escape");
    assert.equal(graphRuns.length, 0, "no motor starter run is sent while the target PSF read waits");

    secondFlowGate.resolve();
    await page.waitForFunction(() => document.title.includes("tiny"));
    await waitFor("the opened flow's Run button is enabled", () => targetRunButton.isEnabled(), 10_000, 50);
    await page.getByRole("button", { name: "Run controls", exact: true }).click();
    await targetRunButton.click();
    await waitFor("the actual flow's run reaches its station", () => graphRuns.length === 1, 10_000, 50);
    assert.equal(graphRuns.length, 1);
    assert.equal(graphRuns[0].stationName, "motor");
    assert.equal(graphRuns[0].flow_file?.endsWith("/flows/tiny.psf"), true);
    assert.deepEqual(graphRuns[0].graph, {
      nodes: [{ id: "tiny-value", type: "constant", params: { value: 42 } }],
      edges: [],
    });
    assert.deepEqual(graphRuns[0].settings, { duration: 3, dt: 0.02, solver: "euler" });
    assert.deepEqual(starts, [{ hub: hubId, path: "packages/motor.pst", sha256: packageSha }]);
  } finally {
    startGate.resolve();
    firstFlowGate.resolve();
    secondFlowGate.resolve();
    await context?.close();
    await chrome?.close();
    await new Promise<void>((done) => {
      if (server.exitCode !== null || server.signalCode !== null) return done();
      server.once("exit", () => done());
      server.kill();
    });
    removeTemp(tmp);
  }
});

test("live Save updates a shared PSF's station reference only to the exact visible hub package", {
  skip: missing,
  timeout: 60_000,
}, async () => {
  const tmp = tempDir("live-station-reference");
  const hub = path.join(tmp, "hub");
  const flowPath = "flows/test.psf";
  const packageFile = path.join(hub, packagePath);
  const flowFile = path.join(hub, flowPath);
  fs.mkdirSync(path.dirname(packageFile), { recursive: true });
  fs.mkdirSync(path.dirname(flowFile), { recursive: true });
  execFileSync(
    "python3",
    [
      "-c",
      "import sys, zipfile; z=zipfile.ZipFile(sys.argv[1], 'w'); z.writestr('station.toml', sys.argv[2]); z.close()",
      packageFile,
      '[station]\nname = "motor"\nversion = "1"\n',
    ],
    { stdio: "ignore" },
  );
  const packageSha = createHash("sha256").update(fs.readFileSync(packageFile)).digest("hex");
  execFileSync(
    "python3",
    [
      "-c",
      [
        "import pathlib, sys, zipfile",
        "root = pathlib.Path(sys.argv[1])",
        "for i in range(127):",
        "    name = f'a-{i:03d}'",
        "    with zipfile.ZipFile(root / f'{name}.pst', 'w') as archive:",
        `        archive.writestr("station.toml", f"[station]\\nname = '{name}'\\nversion = '1'\\n")`,
        "with zipfile.ZipFile(root / 'z-last.pst', 'w') as archive:",
        `    archive.writestr("station.toml", "[station]\\nname = 'z-last'\\nversion = '1'\\n")`,
      ].join("\n"),
      path.dirname(packageFile),
    ],
    { stdio: "ignore" },
  );
  const lastPackageSha = createHash("sha256")
    .update(fs.readFileSync(path.join(hub, "packages", "z-last.pst")))
    .digest("hex");
  const brokenPackage = path.join(hub, "packages", "zz-broken.pst");
  fs.writeFileSync(brokenPackage, "not a zip");
  const aliasPackage = path.join(hub, "packages", "zzz-alias.pst");
  let hasAlias = true;
  try {
    fs.symlinkSync("motor.pst", aliasPackage);
  } catch {
    hasAlias = false;
  }
  const original: StationFlow = {
    paperboat: 1,
    station: { name: "motor", version: "1", sha256: digest("a"), path: "../packages/motor.pst" },
    flow: { nodes: [], edges: [] },
  };
  fs.writeFileSync(flowFile, JSON.stringify(original));
  const cli = path.join(tmp, "paperboat");
  fs.writeFileSync(
    cli,
    `#!/bin/sh\n[ "$*" = "hub list --json" ] || exit 1\necho '${JSON.stringify([{ id: hubId, name: "Synthetic hub", path: hub }])}'\n`,
    { mode: 0o755 },
  );
  const token = "synthetic-live-gateway-token";
  const env = testEnv(tmp, { PAPERBOAT_BIN: cli, PAPERBOAT_GATEWAY_TOKEN: token });
  const web = await port();
  const server = spawnServer(web, hub, env);
  try {
    await waitForServer(web);
    const headers = {
      "X-Paperboat-Gateway": token,
      "X-Paperboat-Hub-Id": hubId,
      "X-Paperboat-Hub-Name": "Synthetic hub",
      "X-Paperboat-Session-Id": "synthetic-live-session",
      "X-Paperboat-Person-Id": "synthetic-live-person",
      "X-Paperboat-Person-Name": "Synthetic person",
      "X-Paperboat-Page": "1",
      "Content-Type": "application/json",
    };
    const base = `http://127.0.0.1:${web}`;
    const query = new URLSearchParams({ hub: hubId, path: flowPath });
    const post = (body: Record<string, unknown>) =>
      fetch(`${base}/__paperboat/hub/live?${query}`, {
        method: "POST",
        headers,
        body: JSON.stringify({ window: "synthetic-window", ...body }),
      });
    const listing = await fetch(`${base}/__paperboat/hub/files?hub=${hubId}`, { headers });
    assert.equal(listing.status, 200);
    const rows = (await listing.json()) as { path: string; station?: Record<string, unknown> }[];
    const visiblePackage = rows.find((row) => row.path === packagePath);
    assert.deepEqual(visiblePackage?.station, { name: "motor", version: "1", sha256: packageSha });
    assert.deepEqual(
      rows.find((row) => row.path === "packages/z-last.pst")?.station,
      { name: "z-last", version: "1", sha256: lastPackageSha },
      "the 129th valid visible package is read despite earlier entries",
    );
    assert.equal(rows.find((row) => row.path === "packages/zz-broken.pst")?.station, undefined);
    if (hasAlias) assert.equal(rows.find((row) => row.path === "packages/zzz-alias.pst")?.station, undefined);
    const joined = await post({ route: "join" });
    assert.equal(joined.status, 200);
    const session = (await joined.json()).session as string;
    const savedReference = {
      name: "motor",
      version: "1",
      sha256: packageSha,
      path: "../packages/motor.pst",
    };
    assert.equal((await post({ route: "save", session, station: savedReference })).status, 200);
    assert.deepEqual(JSON.parse(fs.readFileSync(flowFile, "utf8")).station, savedReference);
    assert.equal((await post({ route: "here", session })).status, 200, "the live room stays joined after rebase");
    assert.equal(
      (await post({ route: "save", session, station: { ...savedReference, sha256: digest("a") } })).status,
      403,
      "a stale or unrelated digest cannot be persisted",
    );
    assert.deepEqual(JSON.parse(fs.readFileSync(flowFile, "utf8")).station, savedReference);
  } finally {
    await new Promise<void>((done) => {
      if (server.exitCode !== null || server.signalCode !== null) return done();
      server.once("exit", () => done());
      server.kill();
    });
    removeTemp(tmp);
  }
});
