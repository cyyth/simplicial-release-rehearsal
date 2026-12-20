import assert from "node:assert/strict";
import fs from "node:fs";
import path from "node:path";
import { test, type TestContext } from "node:test";
import { chromium, type Page } from "playwright-core";
import type { StationFlow } from "../src/protocol.ts";
import {
  browser,
  missing,
  port,
  removeTemp,
  spawnServer,
  spawnStation,
  stopAll,
  tempDir,
  testEnv,
  waitFor,
  waitForServer,
} from "./harness.ts";
import { shortcut } from "./shortcuts.ts";

const initial: StationFlow = {
  paperboat: 1,
  station: { name: "scratchpad" },
  variables: [{ name: "keep", value: 3, type: "number" }],
  run: { duration: 0.1 },
  ui: { lock: { arrange: true } },
  flow: {
    nodes: [
      { id: "n", type: "constant", params: { value: 7 }, pos: [0, 0], comment: "stays" },
      { id: "d", type: "display", pos: [320, 0] },
      { id: "m", type: "constant", params: { value: 4 }, pos: [0, 230] },
      { id: "e", type: "display", pos: [320, 230] },
    ],
    edges: [
      { from: ["n", "y"], to: ["d", "in"] },
      { from: ["m", "y"], to: ["e", "in"] },
    ],
  },
};
const node = (p: Page, id: string) => p.locator(`.pg-flow .react-flow__node[data-id="${id}"]`);
const live = (p: Page, count: number) =>
  p
    .getByText("Live · saved", { exact: true })
    .and(p.getByTitle(` ${count} connected window`))
    .waitFor();
async function open(p: Page, url: string) {
  await p.goto(url);
  await node(p, "n").waitFor();
  await p.waitForTimeout(500); // let the opening fit finish
  await p.getByRole("button", { name: "Edit live", exact: true }).click();
}
async function move(p: Page, id: string, dx: number, dy = 0) {
  const box = await node(p, id).locator(".plate").boundingBox();
  assert.ok(box);
  const x = box.x + box.width / 2,
    y = box.y + box.height / 2;
  await p.mouse.move(x, y);
  await p.mouse.down();
  await p.mouse.move(x + dx, y + dy, { steps: 6 });
  await p.mouse.up();
}
async function setValue(p: Page, id: string, value: string) {
  const n = node(p, id);
  await n.locator(".plate").dblclick();
  const field = n.locator('[aria-label="value"]');
  await field.fill(value);
  await field.press("Enter");
  await p.keyboard.press("Escape");
}

async function servers(t: TestContext, seed: StationFlow) {
  const tmp = tempDir("live");
  const folder = path.join(tmp, "one"),
    other = path.join(tmp, "two");
  const file = path.join(folder, "same.psf");
  for (const dir of [folder, other]) {
    fs.mkdirSync(dir);
    fs.writeFileSync(path.join(dir, "same.psf"), JSON.stringify(seed));
  }
  const disk = (): StationFlow => JSON.parse(fs.readFileSync(file, "utf8"));
  const at = (id: string) => disk().flow.nodes.find((n) => n.id === id)!;
  // Only hub discovery is a fixture. The engine serves the app and runs
  // both WebSocket sessions, and writes the actual files.
  const cli = path.join(tmp, "paperboat");
  fs.writeFileSync(
    cli,
    `#!/bin/sh
[ "$*" = "hub list --json" ] || exit 1
echo '${JSON.stringify([
      { id: "one", path: folder },
      { id: "two", path: other },
    ])}'
`,
    { mode: 0o755 },
  );
  const env = testEnv(tmp, { PAPERBOAT_BIN: cli });
  const web = await port(),
    station = await port(),
    second = await port();
  const base = `http://127.0.0.1:${web}`;
  const url = `${base}/?station=ws://localhost:${station}&open=one:same.psf`;
  const headers = { "X-Paperboat-Page": "1", "Content-Type": "application/json" };
  const server = spawnServer(web, folder, env);
  const kids = [
    server,
    spawnStation(station, folder, env),
    spawnServer(second, other, testEnv(path.join(tmp, "separate"), { PAPERBOAT_BIN: cli })),
  ];
  t.after(() => stopAll(kids).then(() => removeTemp(tmp)));
  await Promise.all([waitForServer(web), waitForServer(second)]);
  return { file, disk, at, url, web, second, base, headers, server, kids, folder, other, env };
}

async function windows(t: TestContext, seed: StationFlow) {
  const running = await servers(t, seed);
  const [bin, args] = browser()!;
  const chrome = await chromium.launch({ executablePath: bin, args });
  t.after(() => chrome.close());
  const errors: string[] = [];
  async function fresh() {
    const p = await (await chrome.newContext({ viewport: { width: 1440, height: 900 } })).newPage();
    p.setDefaultTimeout(12000);
    p.on("pageerror", (e) => errors.push(e.message));
    return p;
  }
  const [a, b] = await Promise.all([fresh(), fresh()]);
  return { ...running, a, b, errors, fresh };
}

test("two windows on a saved hub flow share edits through the page server", {
  skip: missing,
  timeout: 180000,
}, async (t) => {
  const { a, b, file, disk, at, url, errors, fresh, web, second, base, headers, server, kids, folder, other, env } =
    await windows(t, initial);
  try {
    await Promise.all([open(a, url), open(b, url)]);
    await Promise.all([live(a, 2), live(b, 2)]);
    const post = (q: string, body: unknown, h: HeadersInit = headers) =>
      fetch(`${base}/__paperboat/hub/live?${q}`, { method: "POST", headers: h, body: JSON.stringify(body) });
    const target = "hub=one&path=same.psf";
    const join = { route: "join", window: "test" };
    assert.equal((await post(target, join, {})).status, 403);
    assert.equal((await post("hub=two&path=same.psf", join)).status, 403);
    assert.equal((await post("hub=one&path=../two/same.psf", join)).status, 403);
    assert.equal((await post(target, join, { ...headers, "X-Paperboat-Server": "stale" })).status, 409);
    assert.equal(
      (await fetch(`${base}/__paperboat/hub/file?${target}`, { method: "POST", headers, body: "{}" })).status,
      409,
    );

    // Hold the first window's POST until the other writes: a forced
    // stale base, independent of browser timing.
    let release!: () => void;
    const held = new Promise<void>((ok) => {
      release = ok;
    });
    const route = "**/__paperboat/hub/live?*";
    await a.route(route, async (r) => {
      if (r.request().postDataJSON().steps?.length) await held;
      await r.continue();
    });
    const first = a.waitForRequest((r) => r.url().includes("/hub/live?") && r.postDataJSON().steps?.length);
    const viewport = (p: Page) =>
      p.locator(".pg-flow .react-flow__viewport").evaluate((el) => (el as HTMLElement).style.transform);
    const camera = await viewport(a);
    await move(a, "n", 70);
    const original = await first;
    await setValue(b, "n", "19");
    await waitFor("the peer's parameter", () => at("n").params?.value === 19);
    release();
    await waitFor("the rebased move", () => at("n").pos![0] > 0);
    await a.unroute(route);
    await Promise.all([live(a, 2), live(b, 2)]);
    assert.equal(await viewport(a), camera);
    assert.equal(at("n").comment, "stays");
    assert.equal(at("n").params?.value, 19);
    assert.equal(await node(b, "n").evaluate((n) => n.classList.contains("selected")), false);
    await a.keyboard.press(shortcut("z"));
    await waitFor("local undo", () => at("n").pos![0] === 0);
    assert.equal(at("n").params?.value, 19);
    assert.equal((await post(target, original.postDataJSON())).status, 409);
    const malformed = original.postDataJSON();
    malformed.version = (
      await (await post(target, { route: "here", window: malformed.window, session: malformed.session })).json()
    ).version;
    const snapshot = { flow: disk().flow, variables: disk().variables };
    malformed.steps = [{ before: snapshot, after: { ...snapshot, flow: { ...snapshot.flow, nodes: [] } } }];
    assert.equal((await post(target, malformed)).status, 422);
    assert.equal(at("n").pos![0], 0);
    t.diagnostic("Ordered move and parameter change, local undo and stale delivery verified on disk.");

    await a.keyboard.press(shortcut("r"));
    await a.locator(".run-status.status-done").waitFor();
    assert.equal(await b.locator(".run-status.status-done").count(), 0);
    await b.keyboard.press(shortcut("r"));
    await b.locator(".run-status.status-done").waitFor();
    for (const p of [a, b])
      await waitFor("the merged parameter used by the run", async () =>
        (await p.locator(".display output").allTextContents()).includes("19"),
      );
    await a.keyboard.press("Alt+2");
    await b.keyboard.press("Alt+2");
    t.diagnostic("Separate station runs finished.");

    fs.chmodSync(file, 0o444);
    await move(a, "m", 48);
    await a.getByText("Not saved · retrying", { exact: true }).waitFor();
    assert.equal(at("m").pos![0], 0);
    assert.equal(await a.evaluate(() => Object.keys(sessionStorage).some((key) => key.includes("live-flow"))), true);
    fs.chmodSync(file, 0o644);
    await waitFor("the failed write to retry", () => at("m").pos![0] > 0);
    await live(a, 2);

    await a.route(route, (r) => r.abort());
    await move(a, "m", 47);
    await a.getByText("Not saved · retrying", { exact: true }).waitFor();
    const savedX = at("m").pos![0];
    await a.unroute(route);
    await waitFor("reconnect", () => at("m").pos![0] > savedX);
    await live(a, 2);
    t.diagnostic("A refused write and a disconnected edit both survived retry.");

    // A reply lost *after* the durable write is distinct from a network
    // outage before it. Rejoin must acknowledge the prefix exactly once.
    await setValue(a, "m", "8");
    await node(b, "m").getByText("8", { exact: true }).waitFor();
    await live(a, 2);
    let lose!: () => void;
    const reply = new Promise<void>((ok) => {
      lose = ok;
    });
    let dropped = false;
    await a.route(route, async (r) => {
      if (!dropped && r.request().postDataJSON().steps?.length) {
        const response = await r.fetch();
        assert.equal(response.status(), 200);
        dropped = true;
        await reply;
        await r.abort();
      } else await r.continue();
    });
    const positionX = (id: string) => {
      const pos = at(id).pos;
      assert.ok(pos);
      return pos[0];
    };
    const wasX = positionX("n");
    await move(a, "n", 50);
    await waitFor("the move to reach disk", () => dropped);
    // Keep an unsent local edit behind the missing receipt. Both peer
    // edits must count, even though their combined effect is invisible.
    const displayX = positionX("d");
    await move(a, "d", 45);
    await setValue(b, "m", "9");
    await waitFor("first peer value", () => at("m").params?.value === 9);
    await setValue(b, "m", "8");
    await waitFor("restored peer value", () => at("m").params?.value === 8);
    const missed = a.waitForResponse((r) => r.url().includes("/hub/live?") && r.status() === 409);
    lose();
    const interval = (await (await missed).json()).steps;
    assert.equal(interval.length, 3);
    assert.equal(interval[0].by, original.postDataJSON().window);
    assert.ok(interval.slice(1).every((s: { by: string }) => s.by !== interval[0].by));
    await waitFor("rebased unsent move", () => positionX("d") > displayX);
    await live(a, 2);
    await a.unroute(route);
    const saved = positionX("n");
    assert.ok(saved > wasX);
    await a.keyboard.press(shortcut("z"));
    await waitFor("undo unsent move", () => positionX("d") === displayX);
    await a.keyboard.press(shortcut("z"));
    await waitFor("undo once after the dropped acknowledgement", () => positionX("n") === wasX);
    await a.keyboard.press(shortcut("z"));
    await waitFor("an older independent undo", () => positionX("m") === savedX || at("m").params?.value !== 8);
    assert.equal(at("m").params?.value, 8);
    assert.equal(positionX("m"), savedX);
    t.diagnostic("The lost receipt, unsent move and older independent undo preserved the peer's restored value.");

    const c = await fresh();
    await open(c, url.replace(String(web), String(second)).replace("one:same", "two:same"));
    await live(c, 1);
    await live(a, 2);
    await setValue(c, "n", "25");
    const otherFile = path.join(other, "same.psf");
    await waitFor(
      "second hub edit",
      () => JSON.parse(fs.readFileSync(otherFile, "utf8")).flow.nodes[0].params.value === 25,
    );
    assert.equal(at("n").params?.value, 19);
    await live(c, 1);
    await c.keyboard.press(shortcut("w"));
    await c.locator(".pcol").waitFor({ state: "hidden" });
    assert.equal(new URL(c.url()).searchParams.has("open"), false);
    await waitFor("window left the live flow", async () => {
      const r = await fetch(`http://127.0.0.1:${second}/__paperboat/hub/file?hub=two&path=same.psf&compare=1`, {
        method: "POST",
        headers,
        body: JSON.stringify({ before: initial, text: "{}" }),
      });
      return r.status === 409 && (await r.text()).includes("changed on disk");
    });
    assert.equal(JSON.parse(fs.readFileSync(otherFile, "utf8")).flow.nodes[0].params.value, 25);
    await c.context().close();

    // Server identity changes require reopening, never a request sent to
    // a replacement server under the old identity.
    fs.chmodSync(file, 0o444);
    await move(a, "n", 40);
    await a.getByText("Not saved · retrying", { exact: true }).waitFor();
    assert.equal(at("n").pos![0], wasX);
    await stopAll([server]);
    fs.chmodSync(file, 0o644);
    kids.push(spawnServer(web, folder, env));
    await waitForServer(web);
    await a.reload();
    await node(a, "n").waitFor();
    await a.waitForTimeout(500);
    await a.getByRole("button", { name: "Recover live draft", exact: true }).click();
    await live(a, 1);
    await waitFor("the tab's draft to recover on restart", () => at("n").pos![0] > wasX);
    await open(b, url);
    await Promise.all([live(a, 2), live(b, 2)]);
    assert.equal(at("n").params?.value, 19);
    assert.equal(await a.evaluate(() => Object.keys(sessionStorage).some((key) => key.includes("live-flow"))), false);
    t.diagnostic("Independent hub with the same filename and recovery across a server restart verified.");

    await a.getByRole("button", { name: "Add block", exact: true }).click();
    await a.getByLabel("Search blocks").fill("sine");
    await a.locator(".tk-block[aria-selected=true] b").getByText("Sine", { exact: true }).waitFor();
    await a.keyboard.press("Enter");
    await waitFor("addition", () => disk().flow.nodes.length === 5);
    const added = disk().flow.nodes.find((n) => n.type === "sine")!;
    await node(b, added.id).waitFor();
    await node(b, added.id).click();
    await b.keyboard.press("Delete");
    await waitFor("delete", () => disk().flow.nodes.length === 4);
    await node(a, added.id).waitFor({ state: "detached" });

    const wire = a.locator(".pg-flow .wire-hit").first();
    const [x, y] = await wire.evaluate((el: SVGPathElement) => {
      const pt = el.getPointAtLength(el.getTotalLength() / 2);
      const screen = new DOMPoint(pt.x, pt.y).matrixTransform(el.getScreenCTM()!);
      return [screen.x, screen.y];
    });
    await a.mouse.click(x, y);
    await a.keyboard.press("Delete");
    await waitFor("disconnect", () => disk().flow.edges.length === 1);
    await waitFor("peer disconnect", async () => (await b.locator(".pg-flow .wire-hit").count()) === 1);
    const lost = initial.flow.edges.find((e) => e.from[0] !== disk().flow.edges[0].from[0])!;
    const handle = (p: Page, pair: string[]) => node(p, pair[0]).locator(`[data-handleid="${pair[1]}"]`).first();
    await handle(a, lost.from).dragTo(handle(a, lost.to), { force: true });
    await waitFor("connect", () => disk().flow.edges.length === 2);
    await waitFor("peer wire", async () => (await b.locator(".pg-flow .wire-hit").count()) === 2);
    await node(b, lost.from[0]).locator(".plate").click();
    await b.keyboard.press("Delete");
    await waitFor("incident wire removed", () => disk().flow.edges.length === 1 && !at(lost.from[0]));
    assert.ok(disk().flow.edges.every((e) => at(e.from[0]) && at(e.to[0])));
    assert.deepEqual(disk().variables, initial.variables);
    assert.deepEqual(disk().run, initial.run);
    assert.deepEqual(disk().ui, initial.ui);
    assert.equal(JSON.parse(fs.readFileSync(otherFile, "utf8")).flow.nodes[0].params.value, 25);
    t.diagnostic("Add, delete, disconnect, connect, cascading delete, isolation and metadata verified.");
    await node(a, lost.from[0]).waitFor({ state: "detached" });
    // The other ordering: an unconfirmed connection races a peer's
    // deletion. The draft stays available but the connection can't land.
    const last = disk().flow.edges[0];
    const remaining = a.locator(".pg-flow .wire-hit").first();
    const point = await remaining.evaluate((el: SVGPathElement) => {
      const pt = el.getPointAtLength(el.getTotalLength() / 2);
      const screen = new DOMPoint(pt.x, pt.y).matrixTransform(el.getScreenCTM()!);
      return [screen.x, screen.y];
    });
    await a.mouse.click(point[0], point[1]);
    await a.keyboard.press("Delete");
    await waitFor("last wire removed", () => disk().flow.edges.length === 0);
    await b.locator(".pg-flow .wire-hit").waitFor({ state: "detached" });
    let unblock!: () => void;
    const wait = new Promise<void>((ok) => {
      unblock = ok;
    });
    await a.route(route, async (r) => {
      if (r.request().postDataJSON().steps?.length) await wait;
      await r.continue();
    });
    const attempted = a.waitForRequest((r) => r.url().includes("/hub/live?") && r.postDataJSON().steps?.length);
    await handle(a, last.from).dragTo(handle(a, last.to), { force: true });
    await attempted;
    await node(b, last.from[0]).locator(".plate").click();
    await b.keyboard.press("Delete");
    await waitFor("delete wins", () => !at(last.from[0]));
    unblock();
    await a.getByText("Live conflict", { exact: true }).waitFor();
    assert.equal(await a.evaluate(() => Object.keys(sessionStorage).some((key) => key.includes("live-flow"))), true);
    assert.equal(disk().flow.edges.length, 0);
    assert.equal(disk().flow.nodes.length, 2);
    const external = { ...disk(), run: { duration: 123 } };
    fs.writeFileSync(file, JSON.stringify(external));
    await b.getByText("Live conflict", { exact: true }).waitFor();
    assert.deepEqual(disk(), external);
    t.diagnostic("A stale connection was rejected, the draft retained and external changes left intact.");
    assert.deepEqual(errors, []);
  } catch (error) {
    for (const p of [a, b])
      t.diagnostic(
        await p
          .locator("body")
          .innerText()
          .then((s) => s.slice(0, 560))
          .catch(() => "closed"),
      );
    t.diagnostic(JSON.stringify({ errors, graph: disk().flow }));
    throw error;
  }
});

const pairFlow: StationFlow = {
  ...initial,
  flow: {
    nodes: [
      { id: "x", type: "constant", params: { value: 12 }, pos: [0, 0], comment: "stays" },
      { id: "u", type: "display", pos: [360, 0] },
      { id: "y", type: "constant", params: { value: 34 }, pos: [0, 220] },
    ],
    edges: [{ from: ["x", "y"], to: ["u", "in"] }],
  },
};
const button = (p: Page, name: string | RegExp) => p.getByRole("button", { name, exact: typeof name === "string" });
const draft = (p: Page) =>
  p.evaluate(() => Object.entries(sessionStorage).find(([key]) => key.includes("live-flow"))?.[1]);
async function draftDocument(p: Page): Promise<StationFlow> {
  const stored = await draft(p);
  assert.ok(stored);
  return JSON.parse(stored).document;
}

async function pair(t: TestContext, seed = pairFlow, subsystem?: string) {
  const editors = await windows(t, seed);
  if (subsystem) fs.writeFileSync(path.join(editors.folder, "part.pss"), subsystem);
  const { a, b, url, errors } = editors;
  await Promise.all(
    [a, b].map(async (p) => {
      await p.goto(url);
      await node(p, "x").waitFor();
      await p.waitForTimeout(500);
      await button(p, "Edit live").click();
      await live(p, 2);
    }),
  );
  t.after(() => assert.deepEqual(errors, []));
  return editors;
}

test("a peer advancing between reopen and recovery cannot replace a refused draft", { skip: missing }, async (t) => {
  const { a, b, file, disk, at } = await pair(t);
  fs.chmodSync(file, 0o444);
  await setValue(a, "x", "87");
  await button(a, "Not saved · retrying").waitFor();
  const refused = await draft(a);
  assert.ok(refused);
  const document = JSON.parse(refused).document;
  assert.equal(document.flow.nodes[0].params.value, 87);
  assert.deepEqual(disk(), pairFlow);
  const reopen = async () => {
    await a.reload();
    await button(a, "Recover live draft").waitFor();
    await a.waitForTimeout(500);
    assert.equal(await draft(a), refused);
  };
  await reopen();
  fs.chmodSync(file, 0o644);
  await setValue(b, "y", "73");
  await waitFor("peer save", () => at("y").params?.value === 73);
  const peer = disk();
  assert.equal(at("x").params?.value, 12);
  for (let attempt = 0; attempt < 2; attempt++) {
    await a.evaluate(() => {
      new MutationObserver(() => {
        if (/Live · saved/.test(document.body.textContent ?? "")) document.body.dataset.saidSaved = "yes";
      }).observe(document.body, { childList: true, subtree: true, characterData: true });
    });
    await button(a, "Recover live draft").click();
    await button(a, "Live conflict").waitFor();
    assert.equal(await a.locator("body").getAttribute("data-said-saved"), null);
    assert.equal(await draft(a), refused);
    await node(a, "x").getByText("87", { exact: true }).waitFor();
    assert.equal(await a.locator(".pg-flow .dirty").count(), 1);
    await button(a, "Live conflict").click();
    const download = a.waitForEvent("download");
    await button(a, "Download draft").click();
    assert.deepEqual(JSON.parse(fs.readFileSync(await (await download).path(), "utf8")), document);
    assert.deepEqual(disk(), peer);
    if (attempt === 0) await reopen();
  }
  // With the base restored the same draft can be retried. A refused
  // recovery must stay dirty until the file really contains the edit.
  await b.keyboard.press(shortcut("z"));
  await waitFor("original base", () => at("y").params?.value === 34);
  await reopen();
  fs.chmodSync(file, 0o444);
  await button(a, "Recover live draft").click();
  await button(a, "Not saved · retrying").waitFor();
  assert.equal(await draft(a), refused);
  assert.deepEqual(disk(), pairFlow);
  fs.chmodSync(file, 0o644);
  await waitFor("durable recovery", () => at("x").params?.value === 87);
  // Reload after a 403 can leave the old window's lease until it expires.
  await live(a, 2);
  assert.deepEqual(disk(), document);
  assert.equal(await draft(a), undefined);
  await node(b, "x").getByText("87", { exact: true }).waitFor();
});

function binding(name: string): StationFlow {
  const doc = structuredClone(pairFlow);
  Object.assign(doc.flow, { extension: { visible: true } });
  doc.variables = [
    { name, value: 52, type: "number", note: "keep me" },
    { name: "twice", type: "number", expr: `${name} * 2` },
  ];
  doc.flow.nodes[0].params = { value: { var: name } };
  doc.flow.nodes[2].params = { value: { expr: `twice - ${name}` } };
  return doc;
}

const row = (p: Page, name: string) => p.locator(".var-row-head").filter({ has: p.getByText(name, { exact: true }) });
async function rename(p: Page, from: string, to: string) {
  if ((await row(p, from).getAttribute("aria-expanded")) !== "true") await row(p, from).click();
  const name = p.locator(".vedit input").first();
  assert.equal(await name.inputValue(), from);
  await name.fill(to);
  await name.press("Enter");
  await p.keyboard.press("Escape");
}

async function runBound(p: Page) {
  await p.keyboard.press(shortcut("r"));
  await p.locator(".run-status.status-done").waitFor();
  await waitFor("display to show the bound value", async () =>
    (await p.locator(".display output").allTextContents()).includes("52"),
  );
  await p.keyboard.press("Alt+2");
}

function masked(name: string, shadow: boolean) {
  const doc = binding(name);
  const local = shadow ? "hold" : "localGain";
  doc.flow.nodes.push({ id: "v", type: "display", pos: [360, 220] });
  doc.flow.nodes[2].params = { value: { var: local } };
  doc.flow.edges.push({ from: ["y", "y"], to: ["v", "in"] });
  doc.flow.edges[0].points = [[222, 32]];
  doc.flow.groups = [
    {
      id: "inner",
      kind: "subsystem",
      label: "Control",
      nodes: ["y"],
      pos: [-45, 175],
      collapsed: false,
      mask: [{ name: local, type: "number", value: 19 }],
      ...(shadow ? {} : { values: { localGain: { var: name } } }),
    },
  ];
  return doc;
}

async function displays(p: Page) {
  await p.bringToFront();
  await p.keyboard.press(shortcut("r"));
  await p.locator(".run-status.status-done, .run-status.status-failed").first().waitFor();
  const outputs = p.locator(".display output");
  await waitFor("two displays", async () => (await outputs.count()) === 2);
  const values = await outputs.allTextContents();
  await p.keyboard.press("Alt+2");
  return values;
}

for (const shadow of [false, true]) {
  for (const shared of [true, false]) {
    test(`subsystem ${shadow ? "shadow" : "instance"} rename with ${shared ? "Edit live" : "Save"}`, {
      skip: missing,
    }, async (t) => {
      const before = masked("hold", shadow);
      const after = masked("changed", shadow);
      const { a, b, disk, url, fresh, errors } = shared ? await pair(t, before) : await windows(t, before);
      if (!shared) {
        await a.goto(url);
        await node(a, "x").waitFor();
      }
      const expected = ["52", shadow ? "19" : "52"];
      const start = await displays(a);
      assert.deepEqual(start, expected);
      await rename(a, "hold", "changed");
      if (!shared) {
        await a.locator(".pg-flow .dirty").waitFor();
        assert.deepEqual(disk(), before);
        await a.keyboard.press(shortcut("s"));
        await waitFor("ordinary save", () => disk().variables?.[0].name === "changed");
        await b.goto(url);
      }
      await row(b, "changed").waitFor();
      if (shared) await live(a, 2);
      const peer = await displays(b);
      const c = await fresh();
      await c.goto(url);
      await row(c, "changed").waitFor();
      const reopened = await displays(c);
      t.diagnostic(JSON.stringify({ start, peer, reopened }));
      assert.deepEqual({ peer, reopened }, { peer: expected, reopened: expected });
      assert.deepEqual(disk(), after);
      assert.deepEqual(errors, []);
      if (shared) {
        for (const [key, name, doc] of [
          [shortcut("z"), "hold", before],
          [shortcut("y"), "changed", after],
        ] as const) {
          await a.keyboard.press(key);
          await row(b, name).waitFor();
          await live(a, 2);
          assert.deepEqual(disk(), doc);
        }
      }
    });
  }
}

function annotated(name: string, direct = false) {
  const doc = masked(name, false);
  Object.assign(doc, { extra: { title: "retained" } });
  Object.assign(doc.flow.nodes[0], { ext: 37 });
  Object.assign(doc.flow.edges[0], { tag: "signal" });
  if (direct) {
    delete doc.flow.groups;
    doc.flow.nodes[2].params = { value: { expr: `twice - ${name}` } };
  }
  return doc;
}

async function ordinary(t: TestContext, seed: StationFlow) {
  const w = await windows(t, seed);
  t.after(() => assert.deepEqual(w.errors, []));
  await w.a.goto(w.url);
  await node(w.a, "x").waitFor();
  await w.a.waitForTimeout(500);
  return w;
}

const fileReply = (p: Page) =>
  p.waitForResponse((r) => r.request().method() === "POST" && r.url().includes("/hub/file?"));

async function save(p: Page, disk: () => StationFlow, expected: StationFlow) {
  const before = disk();
  const reply = fileReply(p);
  await p.keyboard.press(shortcut("s"));
  const r = await reply;
  assert.equal(r.status(), 200);
  const body = r.request().postDataJSON();
  assert.deepEqual(body.before, before);
  assert.deepEqual(JSON.parse(body.text), expected);
  assert.deepEqual(disk(), expected);
  await p.locator(".pg-flow .dirty").waitFor({ state: "hidden" });
}

function gate() {
  let resolve!: () => void;
  const promise = new Promise<void>((done) => {
    resolve = done;
  });
  return { promise, resolve };
}

// Hold delivery after the real server has replaced the file or refused it.
async function duringSave(p: Page, edit: () => Promise<void>, receipt: "success" | "refused" | "lost" = "success") {
  let held = false;
  const release = gate();
  await p.route(
    "**/__paperboat/hub/file?*",
    async (route) => {
      const response = await route.fetch();
      held = true;
      await release.promise;
      if (receipt === "lost") return route.abort();
      await route.fulfill({ response });
    },
    { times: 1 },
  );
  // Reload can cancel the request during the edit itself.
  const lost =
    receipt === "lost"
      ? p.waitForEvent("requestfailed", (r) => r.method() === "POST" && r.url().includes("/hub/file?"))
      : undefined;
  let reply;
  await p.keyboard.press(shortcut("s"));
  try {
    await waitFor("server to finish the intercepted Save", () => held, 12_000);
    await edit();
    await p.waitForTimeout(350);
    // Start the delivery timeout only when the test is ready to release the reply.
    reply = lost ?? fileReply(p);
  } finally {
    release.resolve();
  }
  const response = await reply;
  if ("status" in response) assert.equal(response.status(), receipt === "refused" ? 403 : 200);
  await p.waitForTimeout(400);
  return JSON.parse(("status" in response ? response.request() : response).postDataJSON().text);
}

test("late Save keeps the newer value dirty through a rename and live join", { skip: missing }, async (t) => {
  const doc = (name: string, value: number) => {
    const d = annotated(name, true);
    d.flow.nodes[2].params = { value };
    return d;
  };
  const { a, b, disk, url, fresh } = await ordinary(t, doc("hold", 34));
  await setValue(a, "y", "73");
  const first = await duringSave(a, () => setValue(a, "y", "87"));
  const dirty = await a.locator(".pg-flow .dirty").count();
  const autosave = await a.evaluate(() => localStorage.getItem("simplicial.autosave:scratchpad"));
  assert.equal(dirty, 1);
  assert.ok(autosave);
  assert.deepEqual(JSON.parse(autosave).project, doc("hold", 87));
  assert.deepEqual(first, doc("hold", 73));
  assert.deepEqual(disk(), first);
  await button(a, "Edit live").click();
  await a.getByText("Save this flow and stop any run before joining.").waitFor();
  await a.keyboard.press("Escape");
  await rename(a, "hold", "changed");
  await save(a, disk, doc("changed", 87));
  assert.equal(await a.evaluate(() => localStorage.getItem("simplicial.autosave:scratchpad")), null);
  const c = await fresh();
  await c.goto(url);
  await row(c, "changed").waitFor();
  assert.deepEqual(await displays(c), ["52", "87"]);
  await b.goto(url);
  await row(b, "changed").waitFor();
  await b.waitForTimeout(500);
  for (const p of [a, b]) await button(p, "Edit live").click();
  for (const p of [a, b]) {
    await live(p, 2);
    await node(p, "y").getByText("87", { exact: true }).waitFor();
    assert.deepEqual(await displays(p), ["52", "87"]);
    assert.equal(await draft(p), undefined);
  }
});

test("a reply for a closed file cannot settle or retarget another project", { skip: missing }, async (t) => {
  const { a, folder, disk } = await ordinary(t, annotated("hold"));
  const other = path.join(folder, "more.psf");
  const read = () => JSON.parse(fs.readFileSync(other, "utf8"));
  fs.writeFileSync(other, JSON.stringify(annotated("other")));
  await rename(a, "hold", "changed");
  await duringSave(a, async () => {
    await a.locator(".ws-files").click();
    await a.locator(".hub-fly .file-row").filter({ hasText: "more.psf" }).click();
    await button(a, "Don't save").click();
    await row(a, "other").waitFor();
    await a.waitForTimeout(350);
    await rename(a, "other", "latest");
  });
  assert.deepEqual(disk(), annotated("changed"));
  assert.deepEqual(read(), annotated("other"));
  assert.equal(await a.locator(".pg-flow .dirty").count(), 1);
  await save(a, read, annotated("latest"));
  assert.deepEqual(disk(), annotated("changed"));
});

test("ordinary Save refuses a removed variable still in use and Undo restores the draft", {
  skip: missing,
}, async (t) => {
  const before = annotated("hold");
  const { a, disk, file } = await ordinary(t, before);
  const original = fs.readFileSync(file);
  await rename(a, "hold", "changed");
  const variable = row(a, "changed");
  if ((await variable.getAttribute("aria-expanded")) !== "true") await variable.click();
  await button(a, "Remove changed").click();
  await variable.waitFor({ state: "hidden" });
  const posts: string[] = [];
  a.on("request", (r) => {
    if (r.method() === "POST" && r.url().includes("/hub/file?")) posts.push(r.url());
  });
  await a.keyboard.press(shortcut("s"));
  await a
    .getByText(/still uses "changed"/)
    .first()
    .waitFor();
  assert.deepEqual(posts, []);
  assert.deepEqual(fs.readFileSync(file), original);
  assert.equal(await a.locator(".pg-flow .dirty").count(), 1);
  const draft = annotated("changed");
  draft.variables?.shift();
  const auto = await a.evaluate(() => localStorage.getItem("simplicial.autosave:scratchpad"));
  assert.ok(auto);
  assert.deepEqual(JSON.parse(auto).project, draft);
  await a.keyboard.press(shortcut("z"));
  await save(a, disk, annotated("changed"));
});

const autosave = (p: Page): Promise<StationFlow | undefined> =>
  p.evaluate(() => JSON.parse(localStorage.getItem("simplicial.autosave:scratchpad") ?? "null")?.project);

async function restoreDraft(p: Page, expected: StationFlow) {
  await p.reload();
  await button(p, "Restore").click();
  await node(p, "x").waitFor();
  await p.locator(".pg-flow .dirty").waitFor();
  await p.waitForTimeout(300);
  assert.deepEqual(await autosave(p), expected);
}

for (const replace of [true, false]) {
  const name = replace ? "hold" : "changed";
  test(`Restore keeps dangling ${name} bindings out of ${replace ? "Replace" : "Save as"}`, {
    skip: missing,
  }, async (t) => {
    const { a, b, file, folder, url, fresh } = await ordinary(t, annotated("hold", replace));
    const original = fs.readFileSync(file);
    const copy = path.join(folder, "recovered.psf");
    const posts: string[] = [];
    a.on("request", (r) => {
      if (r.method() === "POST" && r.url().includes("/hub/file?")) posts.push(r.url());
    });
    if (!replace) await rename(a, "hold", name);
    const variable = row(a, name);
    if ((await variable.getAttribute("aria-expanded")) !== "true") await variable.click();
    await button(a, `Remove ${name}`).click();
    await variable.waitFor({ state: "hidden" });
    const draft = annotated(name, replace);
    draft.variables?.shift();
    const refused = async () => {
      await waitFor(
        "binding refusal or unexpected submission",
        async () => !!posts.length || (await a.getByText(`still uses "${name}"`, { exact: false }).first().isVisible()),
      );
      assert.deepEqual(posts, []);
      assert.deepEqual(fs.readFileSync(file), original);
      assert.equal(fs.existsSync(copy), false);
      assert.equal(await a.locator(".pg-flow .dirty").count(), 1);
      assert.deepEqual(await autosave(a), draft);
    };
    await a.keyboard.press(shortcut("s"));
    await refused();
    // Old drafts contain only the document, time and name.
    if (!replace)
      await a.evaluate((project) => {
        localStorage.setItem(
          "simplicial.autosave:scratchpad",
          JSON.stringify({ project, savedAt: Date.now(), name: "same.psf" }),
        );
      }, draft);
    await restoreDraft(a, draft);
    await a.keyboard.press(replace ? shortcut("s") : shortcut("Shift+s"));
    await button(a, "Replace").waitFor();
    if (!replace) await a.getByLabel("File name", { exact: true }).fill("recovered");
    await button(a, replace ? "Replace" : "Save").click();
    await refused();
    await restoreDraft(a, draft);
    await b.goto(url);
    await row(b, "hold").waitFor();
    assert.deepEqual(await displays(b), ["52", "52"]);
    await a.bringToFront();
    await row(a, "twice").click();
    const formula = a.locator('.vedit input[placeholder="kp / 5"]');
    await formula.fill("104");
    await formula.press("Enter");
    await a.keyboard.press("Escape");
    await setValue(a, "x", "52");
    // The last use alone, either a block formula or a subsystem value,
    // still blocks the write after repairing the global formula and x.
    await a.keyboard.press(shortcut("s"));
    await button(a, "Replace").click();
    const field = replace ? "y.value" : "inner.localGain";
    await a.getByText(`${field} still uses "${name}"`, { exact: false }).first().waitFor();
    assert.deepEqual(posts, []);
    assert.deepEqual(fs.readFileSync(file), original);
    const repaired = structuredClone(draft);
    assert.ok(repaired.variables);
    repaired.variables[0].expr = "104";
    repaired.flow.nodes[0].params = { value: 52 };
    if (replace) {
      await setValue(a, "y", "52");
      repaired.flow.nodes[2].params = { value: 52 };
    } else {
      const gain = node(a, "inner").getByLabel("localGain", { exact: true });
      await gain.fill("52");
      await gain.press("Enter");
      assert.ok(repaired.flow.groups);
      repaired.flow.groups[0].values = { localGain: 52 };
    }
    await a.keyboard.press(shortcut("s"));
    await button(a, "Replace").waitFor();
    if (!replace) await a.getByLabel("File name", { exact: true }).fill("recovered");
    const reply = fileReply(a);
    await button(a, replace ? "Replace" : "Save").click();
    assert.equal((await reply).status(), 200);
    await a.locator(".pg-flow .dirty").waitFor({ state: "hidden" });
    assert.equal(await autosave(a), undefined);
    if (!replace) assert.deepEqual(fs.readFileSync(file), original);
    assert.deepEqual(JSON.parse(fs.readFileSync(replace ? file : copy, "utf8")), repaired);
    const c = await fresh();
    await c.goto(replace ? url : url.replace("same.psf", "recovered.psf"));
    await row(c, "twice").waitFor();
    assert.deepEqual(await displays(c), ["52", "52"]);
  });
}

test("Restore accepts references to a local mask after removing the global of the same name", {
  skip: missing,
}, async (t) => {
  const seed = masked("hold", true);
  seed.flow.nodes[0].params = { value: 52 };
  seed.variables = seed.variables?.slice(0, 1);
  const { a, b, disk, url } = await ordinary(t, seed);
  await row(a, "hold").click();
  await button(a, "Remove hold").click();
  await row(a, "hold").waitFor({ state: "hidden" });
  const expected = structuredClone(seed);
  delete expected.variables;
  await restoreDraft(a, expected);
  await a.keyboard.press(shortcut("s"));
  const reply = fileReply(a);
  await button(a, "Replace").click();
  assert.equal((await reply).status(), 200);
  assert.deepEqual(disk(), expected);
  await b.goto(url);
  await node(b, "x").waitFor();
  assert.deepEqual(await displays(b), ["52", "19"]);
});

function numbered(y: number) {
  const doc = annotated("hold", true);
  doc.flow.nodes[2].params = { value: y };
  return doc;
}

for (const action of ["Undo", "type", "rename"]) {
  test(`pending Save protects a return to the original by ${action}`, { skip: missing }, async (t) => {
    const renaming = action === "rename";
    const original = renaming ? annotated("hold") : numbered(34);
    const { a, b, url, folder, disk } = await ordinary(t, original);
    fs.writeFileSync(path.join(folder, "other.psf"), JSON.stringify(annotated("other")));
    if (renaming) await rename(a, "hold", "changed");
    else await setValue(a, "y", "73");
    await duringSave(a, async () => {
      assert.deepEqual(disk(), renaming ? annotated("changed") : numbered(73));
      if (action === "type") await setValue(a, "y", "34");
      else await a.keyboard.press(shortcut("z"));
      if (renaming) await row(a, "hold").waitFor();
      else await node(a, "y").getByText("34", { exact: true }).waitFor();
      assert.equal(await a.locator(".pg-flow .dirty").count(), 1);
      assert.deepEqual(await autosave(a), original);
      if (action === "type") {
        await a.locator(".ws-files").click();
        await a.locator(".hub-fly .file-row").filter({ hasText: "other.psf" }).click();
      } else await a.keyboard.press(shortcut("w"));
      await button(a, "Don't save").waitFor();
      await button(a, /^Cancel\b/).click();
      assert.equal(await a.locator(".pg-flow .dirty").count(), 1);
      assert.deepEqual(await autosave(a), original);
    });
    assert.deepEqual(await autosave(a), original);
    if (action === "type") {
      await restoreDraft(a, original);
      assert.deepEqual(await displays(a), ["52", "34"]);
    } else {
      await save(a, disk, original);
      await b.goto(url);
      await row(b, "hold").waitFor();
      assert.deepEqual(await displays(b), ["52", renaming ? "52" : "34"]);
    }
  });
}

for (const outcome of ["refused", "lost", "redo", "discard", "reload"] as const) {
  test(`pending Save after Undo with ${outcome}`, { skip: missing }, async (t) => {
    const { a, file, disk } = await ordinary(t, numbered(34));
    const refused = outcome === "refused";
    if (refused) fs.chmodSync(file, 0o444);
    await setValue(a, "y", "73");
    await duringSave(
      a,
      async () => {
        assert.deepEqual(disk(), numbered(refused ? 34 : 73));
        await a.keyboard.press(shortcut("z"));
        await node(a, "y").getByText("34", { exact: true }).waitFor();
        assert.deepEqual(await autosave(a), numbered(34));
        if (outcome === "redo") {
          await a.keyboard.press(shortcut("y"));
          await node(a, "y").getByText("73", { exact: true }).waitFor();
          assert.deepEqual(await autosave(a), numbered(73));
        } else if (outcome === "discard") {
          await a.keyboard.press(shortcut("w"));
          await button(a, "Don't save").click();
        } else if (outcome === "reload") {
          await a.keyboard.press(shortcut("w"));
          await button(a, /^Cancel\b/).click();
          await restoreDraft(a, numbered(34));
        }
      },
      refused ? "refused" : outcome === "lost" || outcome === "reload" ? "lost" : "success",
    );

    if (outcome === "lost" || outcome === "reload") {
      if (outcome === "lost") {
        await a
          .getByText(/did not confirm the save/)
          .first()
          .waitFor();
        // A later refusal cannot resolve the earlier lost reply.
        const conflict = fileReply(a);
        await a.keyboard.press(shortcut("s"));
        assert.equal((await conflict).status(), 409);
        await a.keyboard.press(shortcut("w"));
        await button(a, /^Cancel\b/).click();
        await restoreDraft(a, numbered(34));
      }
      assert.equal(await a.locator(".pg-flow .dirty").count(), 1);
      assert.deepEqual(await displays(a), ["52", "34"]);
      assert.deepEqual(disk(), numbered(73));
      return;
    }
    assert.equal(await a.locator(".pg-flow .dirty").count(), 0);
    assert.equal(await autosave(a), undefined);
    assert.deepEqual(disk(), numbered(refused ? 34 : 73));
    if (refused) {
      fs.chmodSync(file, 0o600);
      await a.keyboard.press(shortcut("y"));
      await save(a, disk, numbered(73));
    }
  });
}

test("ordinary deletion across Save restores complete blocks and wires in order", { skip: missing }, async (t) => {
  const original = annotated("hold");
  Object.assign(original.flow.nodes[0], { ext: 611 });
  const { a, b, disk, url } = await ordinary(t, original);
  const deleted = structuredClone(original);
  deleted.flow.nodes.shift();
  deleted.flow.edges.shift();
  await node(a, "x").locator(".plate").click();
  await a.keyboard.press("Delete");
  await save(a, disk, deleted);
  for (const key of ["z", "y", "z"]) {
    await a.keyboard.press(shortcut(key));
    await save(a, disk, key === "z" ? original : deleted);
  }
  await b.goto(url);
  await node(b, "x").waitFor();
  assert.deepEqual(await displays(b), ["52", "52"]);
  assert.deepEqual(disk(), original);
});

test("a new block reusing a deleted ID starts without its extensions", { skip: missing }, async (t) => {
  const original = annotated("hold");
  const id = "sine-1";
  original.flow.nodes.unshift({ id, type: "sine", pos: [0, -180] });
  Object.assign(original.flow.nodes[0], { ext: 611 });
  const { a, disk } = await ordinary(t, original);
  await node(a, id).locator(".plate").click();
  await a.keyboard.press("Delete");
  await node(a, id).waitFor({ state: "detached" });
  await button(a, "Add block").click();
  await a.getByLabel("Search blocks").fill("sine");
  await a.locator(".tk-block[aria-selected=true] b").getByText("Sine", { exact: true }).waitFor();
  await a.keyboard.press("Enter");
  await node(a, id).waitFor();
  const reply = fileReply(a);
  await a.keyboard.press(shortcut("s"));
  assert.equal((await reply).status(), 200);
  const added = disk().flow.nodes.find((n) => n.id === id);
  assert.ok(added);
  assert.equal("ext" in added, false);
  assert.deepEqual(disk().flow.nodes.slice(0, -1), original.flow.nodes.slice(1));
  await a.keyboard.press(shortcut("z"));
  await a.keyboard.press(shortcut("z"));
  await save(a, disk, original);
});

for (const direct of [false, true]) {
  const kind = direct ? "formula" : "mask";
  test(`late Save keeps the last of three renames with a ${kind}`, { skip: missing }, async (t) => {
    const { a, b, disk, url } = await ordinary(t, annotated("hold", direct));
    await rename(a, "hold", "firstName");
    const first = await duringSave(a, () => rename(a, "firstName", "secondName"));
    assert.deepEqual(first, annotated("firstName", direct));
    const dirty = await a.locator(".pg-flow .dirty").count();
    await rename(a, "secondName", "thirdName");
    await save(a, disk, annotated("thirdName", direct));
    assert.equal(dirty, 1);
    await b.goto(url);
    await row(b, "thirdName").waitFor();
    assert.deepEqual(await displays(b), ["52", "52"]);
  });

  test(`ordinary rename with a ${kind} stays atomic across Save, Undo and Redo`, { skip: missing }, async (t) => {
    const before = annotated("hold", direct);
    const after = annotated("changed", direct);
    const { a, b, disk, url } = await ordinary(t, before);
    await rename(a, "hold", "changed");
    await save(a, disk, after);
    await a.keyboard.press(shortcut("z"));
    await save(a, disk, before);
    await b.goto(url);
    await row(b, "hold").waitFor();
    assert.deepEqual(await displays(b), ["52", "52"]);
    await a.keyboard.press(shortcut("y"));
    await save(a, disk, after);
  });
}

test("ordinary consecutive renames, move and repeated Save preserve the whole file", { skip: missing }, async (t) => {
  const before = annotated("hold");
  const after = annotated("changed");
  const { a, b, disk, url } = await ordinary(t, before);
  await rename(a, "hold", "changed");
  await rename(a, "twice", "doublePower");
  await a.keyboard.press(shortcut("z"));
  await save(a, disk, after);
  await save(a, disk, after);
  const both = structuredClone(after);
  assert.ok(both.variables);
  both.variables[1].name = "doublePower";
  await a.keyboard.press(shortcut("y"));
  await save(a, disk, both);
  await a.keyboard.press(shortcut("z"));
  await save(a, disk, after);
  await a.keyboard.press(shortcut("z"));
  await save(a, disk, before);
  await move(a, "x", 50, 25);
  await rename(a, "hold", "changed");
  const moved = structuredClone(after);
  const reply = fileReply(a);
  await a.keyboard.press(shortcut("s"));
  assert.equal((await reply).status(), 200);
  moved.flow.nodes[0].pos = disk().flow.nodes[0].pos;
  assert.ok(moved.flow.nodes[0].pos && moved.flow.nodes[0].pos[0] > 0);
  assert.deepEqual(disk(), moved);
  await a.keyboard.press(shortcut("z"));
  before.flow.nodes[0].pos = moved.flow.nodes[0].pos;
  await save(a, disk, before);
  await a.keyboard.press(shortcut("z"));
  await save(a, disk, annotated("hold"));
  await a.keyboard.press(shortcut("y"));
  await a.keyboard.press(shortcut("y"));
  await save(a, disk, moved);
  await setValue(a, "x", "71");
  await a.keyboard.press(shortcut("z"));
  await save(a, disk, moved);
  await b.goto(url);
  await row(b, "changed").waitFor();
  assert.deepEqual(await displays(b), ["52", "52"]);
});

test("ordinary unchanged Save preserves explicit flags, ordering and implicit defaults", {
  skip: missing,
}, async (t) => {
  const seed = annotated("hold");
  const { a, disk } = await ordinary(t, seed);
  await save(a, disk, seed);
  await save(a, disk, seed);
});

test("recover a queued rename and move as separate steps after reload", { skip: missing }, async (t) => {
  const seed = annotated("hold");
  const { a, b, disk } = await pair(t, seed);
  const release = gate();
  const held = gate();
  let paused = false;
  await a.route("**/__paperboat/hub/live?*", async (route) => {
    if (paused || !route.request().postDataJSON().steps?.length) return route.continue();
    paused = true;
    held.resolve();
    await release.promise;
    await route.abort();
  });
  try {
    await rename(a, "hold", "changed");
    await held.promise;
    await move(a, "x", 49, 24);
    await a.reload();
  } finally {
    release.resolve();
  }
  await button(a, "Recover live draft").waitFor();
  const renamed = annotated("changed");
  const target = structuredClone(renamed);
  target.flow.nodes[0].pos = (await draftDocument(a)).flow.nodes[0].pos;
  assert.ok(target.flow.nodes[0].pos && target.flow.nodes[0].pos[0] > 0);
  assert.deepEqual(await draftDocument(a), target);
  assert.deepEqual(disk(), seed);
  await a.waitForTimeout(500);
  const batches: unknown[] = [];
  a.on("request", (r) => {
    if (r.url().includes("/hub/live?") && r.postDataJSON().steps) batches.push(r.postDataJSON().steps);
  });
  await button(a, "Recover live draft").click();
  await button(a, /Live conflict|Live · saved/).waitFor();
  assert.deepEqual(disk(), target);
  const shared = ({ flow, variables }: StationFlow) => ({ flow, variables });
  assert.deepEqual(batches, [
    [
      { before: shared(seed), after: shared(renamed) },
      { before: shared(renamed), after: shared(target) },
    ],
  ]);
  assert.equal(await draft(a), undefined);
  await row(b, "changed").waitFor();
  assert.deepEqual(await displays(b), ["52", "52"]);
});

function nested(name: string) {
  const doc = masked(name, false);
  assert.ok(doc.flow.groups);
  const inner = doc.flow.groups[0];
  inner.parent = "outer";
  inner.values = { localGain: { expr: `${name} + offset - 1` } };
  doc.flow.nodes[2].params = { value: { expr: "localGain + offset - 1" } };
  doc.flow.groups.push({
    id: "outer",
    kind: "subsystem",
    nodes: [],
    pos: [-80, 140],
    mask: [{ name: "offset", type: "number", value: 1 }],
  });
  return doc;
}

test("a nested instance formula refuses capture and partial writes, retries once and joins a stale view", {
  skip: missing,
}, async (t) => {
  const before = nested("hold"),
    after = nested("changed");
  const { a, b, base, headers, file, disk, fresh, url } = await pair(t, before);
  const original = fs.readFileSync(file);
  const c = await fresh();
  await c.goto(url);
  await row(c, "hold").waitFor();
  await row(a, "hold").click();
  const field = a.locator(".vedit input").first();
  await field.fill("offset");
  await field.press("Enter");
  await a.getByText(/local parameter.*Choose another name/).waitFor();
  assert.equal(await field.inputValue(), "offset");
  assert.equal(await draft(a), undefined);
  assert.deepEqual(fs.readFileSync(file), original);

  fs.chmodSync(file, 0o444);
  const sent = a.waitForRequest((r) => r.url().includes("/hub/live?") && r.postDataJSON().steps?.length);
  await field.fill("changed");
  await field.press("Enter");
  await button(a, "Not saved · retrying").waitFor();
  assert.deepEqual(await draftDocument(a), after);
  await row(b, "hold").waitFor();
  const request = (await sent).postDataJSON();
  assert.equal(request.steps.length, 1);
  const { before: prev, after: next } = request.steps[0];
  const submit = (steps: unknown[]) =>
    fetch(`${base}/__paperboat/hub/live?hub=one&path=same.psf`, {
      method: "POST",
      headers,
      body: JSON.stringify({ ...request, steps }),
    });
  const groups = after.flow.groups;
  assert.ok(groups);
  const invalid = [
    { ...next, flow: before.flow },
    { ...next, flow: { ...after.flow, groups: before.flow.groups } },
    { ...prev, flow: after.flow },
    { ...next, flow: { ...after.flow, groups: groups.slice(0, 1) } },
    { ...next, flow: { ...after.flow, groups: groups.map((g) => ({ ...g, label: "changed" })) } },
    { ...next, flow: { ...after.flow, groups: groups.map((g) => ({ ...g, mask: [] })) } },
    {
      ...next,
      flow: {
        ...after.flow,
        groups: groups.map((g) => ({ ...g, source: { name: "x", path: "other.pss" } })),
      },
    },
    { ...next, flow: { ...after.flow, groups: groups.map((g) => ({ ...g, values: { localGain: 71 } })) } },
    { ...next, variables: nested("offset").variables, flow: nested("offset").flow },
  ];
  for (const bad of invalid) assert.equal((await submit([{ before: prev, after: bad }])).status, 422);
  // A bad tail must also keep a valid first step off disk.
  assert.equal((await submit([...request.steps, { before: next, after: invalid[1] }])).status, 422);
  assert.deepEqual(fs.readFileSync(file), original);
  assert.deepEqual(await draftDocument(a), after);
  const ack = a.waitForResponse(
    (r) => r.url().includes("/hub/live?") && r.status() === 200 && r.request().postDataJSON().steps?.length,
  );
  fs.chmodSync(file, 0o644);
  assert.equal((await (await ack).json()).version, 1);
  await live(a, 2);
  assert.equal(await draft(a), undefined);
  assert.deepEqual(disk(), after);
  await row(b, "changed").waitFor();
  assert.deepEqual(await displays(b), ["52", "52"]);
  await button(c, "Edit live").click();
  await live(c, 3);
  await row(c, "changed").waitFor();
  assert.deepEqual(await displays(c), ["52", "52"]);
  assert.deepEqual(disk(), after);
});

const subsystem = JSON.stringify({
  paperboat: 1,
  kind: "subsystem",
  name: "part",
  params: [
    { name: "hold", type: "number", value: 19 },
    { name: "localGain", type: "number", value: 1 },
  ],
  flow: { nodes: [{ id: "y", type: "constant", params: { value: { var: "localGain" } }, pos: [0, 0] }], edges: [] },
});
const linked = (name: string) => {
  const doc = annotated(name);
  Object.assign(doc.flow, { custom: "alive" });
  doc.flow.nodes.splice(2, 1);
  doc.flow.edges[1].from[0] = "inner/y";
  doc.flow.groups = [
    {
      id: "inner",
      kind: "subsystem",
      nodes: [],
      pos: [0, 220],
      source: { name: "part", path: "part.pss" },
      values: { hold: { var: name }, localGain: { expr: "hold + 1" } },
    },
  ];
  return doc;
};

function mutual() {
  const doc = annotated("hold");
  doc.variables?.pop();
  doc.flow.nodes[0].params = { value: 52 };
  assert.ok(doc.flow.groups);
  const group = doc.flow.groups[0];
  group.mask?.unshift({ name: "hold", type: "number", value: 19 });
  group.values = { hold: { var: "localGain" }, localGain: { var: "hold" } };
  return doc;
}

test("mutual mask bindings protect Save and recovered Replace", { skip: missing }, async (t) => {
  const seed = mutual();
  const { a, b, file, url, fresh } = await ordinary(t, seed);
  const bytes = fs.readFileSync(file);
  const posts: string[] = [];
  a.on("request", (r) => {
    if (r.method() === "POST" && r.url().includes("/hub/file?")) posts.push(r.url());
  });
  assert.deepEqual(await displays(a), ["52", "52"]);
  await row(a, "hold").click();
  await button(a, "Remove hold").click();
  await row(a, "hold").waitFor({ state: "hidden" });
  const removed = structuredClone(seed);
  delete removed.variables;
  for (const restored of [false, true]) {
    if (restored) await restoreDraft(a, removed);
    await a.keyboard.press(shortcut("s"));
    if (restored) await button(a, "Replace").click();
    await waitFor(
      "binding check",
      async () =>
        !!posts.length ||
        (await a
          .getByText(/y.value still uses "hold"/)
          .first()
          .isVisible()),
    );
    assert.deepEqual(posts, []);
    assert.deepEqual(fs.readFileSync(file), bytes);
    assert.deepEqual(await autosave(a), removed);
  }
  await restoreDraft(a, removed);
  await b.goto(url);
  await row(b, "hold").waitFor();
  assert.deepEqual(await displays(b), ["52", "52"]);
  await a.bringToFront();
  await button(a, "Variable").click();
  const number = a.locator(".vedit input").nth(1);
  await number.fill("52");
  await number.press("Enter");
  await rename(a, "x", "hold");
  await row(a, "hold").waitFor();
  await a.keyboard.press(shortcut("s"));
  const reply = fileReply(a);
  await button(a, "Replace").click();
  assert.equal((await reply).status(), 200);
  assert.equal(posts.length, 1);
  const c = await fresh();
  await c.goto(url);
  await row(c, "hold").waitFor();
  assert.deepEqual(await displays(c), ["52", "52"]);
});

test("mutual mask bindings refuse a live rename before submission and keep both editors usable", {
  skip: missing,
}, async (t) => {
  const { a, b, file, url, fresh, at } = await pair(t, mutual());
  const bytes = fs.readFileSync(file);
  const posts: string[] = [];
  a.on("request", (r) => {
    if (r.url().includes("/hub/live?") && r.postDataJSON().steps?.length) posts.push(r.url());
  });
  assert.deepEqual(await displays(a), ["52", "52"]);
  await row(a, "hold").click();
  const field = a.locator(".vedit input").first();
  await field.fill("changed");
  await field.press("Enter");
  await waitFor(
    "rename check",
    async () =>
      !!posts.length ||
      (await a
        .getByText(/still uses "hold"/)
        .first()
        .isVisible()),
  );
  assert.deepEqual(posts, []);
  assert.deepEqual(fs.readFileSync(file), bytes);
  await a.keyboard.press("Escape");
  assert.deepEqual(await displays(b), ["52", "52"]);
  const c = await fresh();
  await c.goto(url);
  await row(c, "hold").waitFor();
  assert.deepEqual(await displays(c), ["52", "52"]);
  await a.bringToFront();
  await move(a, "x", 48);
  await waitFor("subsequent edit", () => at("x").pos![0] > 0);
  await live(a, 2);
  await live(b, 2);
});

for (const source of [false, true]) {
  test(`direct writer refuses rename and removal through a ${source ? "linked" : "local"} mask without advancing the revision`, {
    skip: missing,
  }, async (t) => {
    const seed = source ? linked("hold") : mutual();
    if (source) {
      seed.variables?.pop();
      seed.flow.nodes[0].params = { value: 52 };
      assert.ok(seed.flow.groups);
      seed.flow.groups[0].values = { hold: { var: "localGain" }, localGain: { var: "hold" } };
    }
    const { base, headers, file, folder } = await servers(t, seed);
    if (source) fs.writeFileSync(path.join(folder, "part.pss"), subsystem);
    const bytes = fs.readFileSync(file);
    const post = (body: object) =>
      fetch(base + "/__paperboat/hub/live?hub=one&path=same.psf", {
        method: "POST",
        headers,
        body: JSON.stringify({ window: "writer", ...body }),
      });
    const joined = await post({ route: "join" });
    assert.equal(joined.status, 200);
    const { session, epoch, version, text } = await joined.json();
    const before = JSON.parse(text);
    const write = (after: unknown) =>
      post({ route: "steps", session, epoch, version, batch: "edit", steps: [{ before, after }] });
    for (const variables of [[{ ...before.variables[0], name: "changed" }], []]) {
      const response = await write({ ...before, variables });
      assert.equal(response.status, 422);
      assert.match((await response.json()).why, /bindings/);
      assert.deepEqual(fs.readFileSync(file), bytes);
      assert.equal((await (await post({ route: "here", session })).json()).version, version);
    }
    const moved = structuredClone(before);
    moved.flow.nodes[0].pos[0] = 48;
    assert.equal((await (await write(moved)).json()).version, version + 1);
  });
}

for (const replace of [false, true]) {
  test(`linked recovery after refusal preserves the submitted file on ${replace ? "Replace" : "Save as"}`, {
    skip: missing,
  }, async (t) => {
    const { a, b, file, url, folder } = await windows(t, linked("hold"));
    const part = path.join(folder, "part.pss");
    fs.writeFileSync(part, subsystem);
    await a.goto(url);
    await row(a, "hold").waitFor();
    assert.deepEqual(await displays(a), ["52", "53"]);
    await rename(a, "hold", "changed");
    const bytes = fs.readFileSync(file);
    fs.chmodSync(file, 0o444);
    const refused = fileReply(a);
    await a.keyboard.press(shortcut("s"));
    const response = await refused;
    assert.equal(response.status(), 403);
    const intended = JSON.parse(response.request().postDataJSON().text);
    assert.deepEqual(intended, linked("changed"));
    assert.deepEqual(await autosave(a), intended);
    assert.deepEqual(fs.readFileSync(file), bytes);
    fs.chmodSync(file, 0o600);
    await a.reload();
    await button(a, "Restore").click();
    await row(a, "changed").waitFor();
    await a.locator(".pg-flow .dirty").waitFor();
    assert.deepEqual(await displays(a), ["52", "53"]);
    await a.keyboard.press(shortcut("s"));
    await button(a, "Replace").waitFor();
    if (!replace) await a.getByLabel("File name", { exact: true }).fill("copy");
    const accepted = fileReply(a);
    await button(a, replace ? "Replace" : "Save").click();
    const written = await accepted;
    assert.equal(written.status(), 200);
    assert.deepEqual(written.request().postDataJSON(), intended);
    const target = replace ? "same.psf" : "copy.psf";
    assert.deepEqual(JSON.parse(fs.readFileSync(path.join(folder, target), "utf8")), intended);
    if (!replace) assert.deepEqual(fs.readFileSync(file), bytes);
    assert.equal(fs.readFileSync(part, "utf8"), subsystem);
    await b.goto(url.replace("same.psf", target));
    await row(b, "changed").waitFor();
    assert.deepEqual(await displays(b), ["52", "53"]);
  });
}

test("an older expanded linked draft can be rescued but cannot replace a file", { skip: missing }, async (t) => {
  const { a, b, file, folder, url } = await windows(t, linked("hold"));
  fs.writeFileSync(path.join(folder, "part.pss"), subsystem);
  const bytes = fs.readFileSync(file);
  await a.goto(url);
  await row(a, "hold").waitFor();
  await a.waitForTimeout(500);
  await rename(a, "hold", "changed");
  await a.locator(".pg-flow .dirty").waitFor();
  // Before linked drafts included the file, only the expanded editor view survived.
  await a.evaluate(() => {
    const key = "simplicial.autosave:scratchpad";
    const { name, savedAt, expanded, project } = JSON.parse(localStorage.getItem(key) ?? "null");
    const { paperboat, station, variables, run } = project;
    localStorage.setItem(
      key,
      JSON.stringify({ name, savedAt, project: { paperboat, station, variables, run, flow: expanded } }),
    );
  });
  for (let reload = 0; reload < 2; reload++) {
    await a.reload();
    await button(a, "Restore").click();
    await row(a, "changed").waitFor();
    await a.locator(".pg-flow .dirty").waitFor();
    await a.keyboard.press(shortcut("s"));
    await button(a, "Replace").click();
    await a
      .getByText(/Save a copy under a new name/)
      .first()
      .waitFor();
    assert.deepEqual(fs.readFileSync(file), bytes);
    assert.ok(await autosave(a));
  }
  await a.keyboard.press(shortcut("s"));
  await button(a, "Replace").waitFor();
  await a.getByLabel("File name", { exact: true }).fill("copy");
  const accepted = fileReply(a);
  await button(a, "Save").click();
  const request = await accepted;
  assert.equal(request.status(), 200);
  const duplicate = await a.request.post(request.url(), { headers: { "X-Paperboat-Page": "1" }, data: {} });
  assert.equal(duplicate.status(), 409);
  assert.deepEqual(fs.readFileSync(file), bytes);
  await b.goto(url.replace("same.psf", "copy.psf"));
  await row(b, "changed").waitFor();
  assert.deepEqual(await displays(b), ["52", "53"]);
});

test("same endpoints with different wire records stay dirty across a late Save", { skip: missing }, async (t) => {
  const seed = structuredClone(pairFlow);
  seed.flow.edges = [{ from: ["y", "y"], to: ["u", "in"] }];
  const fresh = structuredClone(seed);
  Object.assign(seed.flow.edges[0], { tag: "original", meta: { preserve: 7 } });
  const { a, disk, folder } = await ordinary(t, seed);
  fs.writeFileSync(path.join(folder, "other.psf"), JSON.stringify(pairFlow));
  const hit = a.locator(".pg-flow .wire-hit");
  const point = await hit.evaluate((el: SVGPathElement) => {
    const mid = el.getPointAtLength(el.getTotalLength() / 2);
    const matrix = el.getScreenCTM();
    if (!matrix) throw new Error("wire is not visible");
    const pt = new DOMPoint(mid.x, mid.y).matrixTransform(matrix);
    return { x: pt.x, y: pt.y };
  });
  await a.mouse.click(point.x, point.y);
  await a.keyboard.press("Delete");
  await hit.waitFor({ state: "detached" });
  await save(a, disk, { ...seed, flow: { ...seed.flow, edges: [] } });
  await node(a, "y")
    .locator('[data-handleid="y"]')
    .dragTo(node(a, "u").locator('[data-handleid="in"]'), { force: true });
  await hit.waitFor({ state: "attached" });
  await duringSave(a, async () => {
    assert.deepEqual(disk(), fresh);
    await a.keyboard.press(shortcut("z"));
    await hit.waitFor({ state: "detached" });
    await a.keyboard.press(shortcut("z"));
    await hit.waitFor({ state: "attached" });
    await waitFor(
      "original wire",
      async () => JSON.stringify((await autosave(a))?.flow.edges) === JSON.stringify(seed.flow.edges),
    );
  });
  assert.equal(await a.locator(".pg-flow .dirty").count(), 1);
  assert.deepEqual(await autosave(a), seed);
  await button(a, "Edit live").click();
  await a.getByText("Save this flow and stop any run before joining.").waitFor();
  await a.keyboard.press("Escape");
  await a.keyboard.press(shortcut("w"));
  await button(a, "Don't save").waitFor();
  await button(a, /^Cancel\b/).click();
  await a.locator(".ws-files").click();
  await a.locator(".hub-fly .file-row").filter({ hasText: "other.psf" }).click();
  await button(a, "Don't save").waitFor();
  await button(a, /^Cancel\b/).click();
  await a.keyboard.press(shortcut("y"));
  await hit.waitFor({ state: "detached" });
  await a.keyboard.press(shortcut("y"));
  await hit.waitFor({ state: "attached" });
  await a.locator(".pg-flow .dirty").waitFor({ state: "hidden" });
  assert.equal(await autosave(a), undefined);
  await a.keyboard.press(shortcut("z"));
  await hit.waitFor({ state: "detached" });
  await a.keyboard.press(shortcut("z"));
  await hit.waitFor({ state: "attached" });
  await restoreDraft(a, seed);
  await a.keyboard.press(shortcut("s"));
  const reply = fileReply(a);
  await button(a, "Replace").click();
  assert.equal((await reply).status(), 200);
  assert.deepEqual(disk(), seed);
});

test("a linked instance sees its other parameters, leaves its source alone and follows undo", {
  skip: missing,
}, async (t) => {
  const before = linked("hold");
  const { a, b, disk, folder } = await pair(t, before, subsystem);
  assert.deepEqual(await displays(a), ["52", "53"]);
  await rename(a, "hold", "changed");
  await row(b, "changed").waitFor();
  assert.deepEqual(disk(), linked("changed"));
  assert.deepEqual(await displays(b), ["52", "53"]);
  await a.keyboard.press(shortcut("z"));
  await row(b, "hold").waitFor();
  assert.deepEqual(disk(), before);
  assert.equal(fs.readFileSync(path.join(folder, "part.pss"), "utf8"), subsystem);
});

test("a pending subsystem rename cannot overwrite a peer binding", { skip: missing }, async (t) => {
  const before = masked("hold", false);
  const { a, b, disk, at } = await pair(t, before);
  let release!: () => void;
  const gate = new Promise<void>((resolve) => {
    release = resolve;
  });
  await a.route("**/__paperboat/hub/live?*", async (r) => {
    if (r.request().postDataJSON().steps?.length) await gate;
    await r.continue();
  });
  const sent = a.waitForRequest((r) => r.url().includes("/hub/live?") && r.postDataJSON().steps?.length);
  try {
    await rename(a, "hold", "changed");
    await sent;
    await setValue(b, "x", "71");
    await waitFor("peer to change the binding", () => at("x").params?.value === 71);
  } finally {
    release();
  }
  await button(a, "Live conflict").waitFor();
  const peer = masked("hold", false);
  peer.flow.nodes[0].params = { value: 71 };
  assert.deepEqual(disk(), peer);
  assert.deepEqual(await draftDocument(a), masked("changed", false));
  assert.deepEqual(await displays(b), ["71", "52"]);
});

test("rename, undo and redo save definitions, formulas and bindings in one revision each", {
  skip: missing,
}, async (t) => {
  const before = binding("hold"),
    after = binding("changed");
  const { a, b, file, disk, headers, base } = await pair(t, before);
  await runBound(a);
  await row(b, "twice").click();
  const formula = b.locator('.vedit input[placeholder="kp / 5"]');
  assert.equal(await formula.inputValue(), "hold * 2");
  fs.chmodSync(file, 0o444);
  const sent = a.waitForRequest((r) => r.url().includes("/hub/live?") && r.postDataJSON().steps?.length);
  await rename(a, "hold", "changed");
  await button(a, "Not saved · retrying").waitFor();
  assert.deepEqual(disk(), before);
  await row(b, "hold").waitFor();
  assert.deepEqual(await draftDocument(a), after);
  // The writer must refuse the rename with even one stale formula and
  // keep the same revision available for the complete retry.
  const partial = (await sent).postDataJSON();
  assert.equal(partial.steps.length, 1);
  partial.steps[0].after.variables[1].expr = "hold * 2";
  const response = await fetch(`${base}/__paperboat/hub/live?hub=one&path=same.psf`, {
    method: "POST",
    headers,
    body: JSON.stringify(partial),
  });
  assert.equal(response.status, 422);
  const saved = a.waitForResponse(
    (r) => r.url().includes("/hub/live?") && r.status() === 200 && r.request().postDataJSON().steps?.length,
  );
  fs.chmodSync(file, 0o644);
  assert.equal((await (await saved).json()).version, 1);
  await live(a, 2);
  assert.deepEqual(disk(), after);
  assert.equal(await a.locator(".pg-flow .dirty").count(), 0);
  await row(b, "changed").waitFor();
  assert.equal(await formula.inputValue(), "changed * 2");
  await runBound(b);
  for (const [key, name, expected] of [
    [shortcut("z"), "hold", before],
    [shortcut("y"), "changed", after],
  ] as const) {
    await a.keyboard.press(key);
    await row(b, name).waitFor();
    await live(a, 2);
    assert.deepEqual(disk(), expected);
  }
  await a.reload();
  await row(a, "changed").waitFor();
  await runBound(a);
});

test("a rename merges with a concurrent move and conflicts with a competing rename", { skip: missing }, async (t) => {
  const { a, b, disk, at } = await pair(t, binding("hold"));
  const route = "**/__paperboat/hub/live?*";
  let gate = Promise.resolve();
  await a.route(route, async (r) => {
    if (r.request().postDataJSON().steps?.length) await gate;
    await r.continue();
  });
  const race = async (from: string, to: string, other: () => Promise<void>) => {
    let resume!: () => void;
    gate = new Promise<void>((resolve) => {
      resume = resolve;
    });
    const sent = a.waitForRequest((r) => r.url().includes("/hub/live?") && r.postDataJSON().steps?.length);
    try {
      await rename(a, from, to);
      await sent;
      await other();
    } finally {
      resume();
    }
    assert.equal((await (await sent).response())?.status(), 409);
  };
  await race("hold", "changed", async () => {
    await b.bringToFront();
    await move(b, "u", 42);
    await waitFor("concurrent move", () => at("u").pos?.[0] !== 360);
  });
  await row(b, "changed").waitFor();
  const position = at("u").pos;
  assert.ok(position && position[0] > 360, JSON.stringify(position));
  const moved = (name: string) => {
    const doc = binding(name);
    doc.flow.nodes[1].pos = position;
    return doc;
  };
  assert.deepEqual(disk(), moved("changed"));
  await race("changed", "mine", async () => {
    await rename(b, "changed", "theirs");
    await waitFor("competing rename", () => disk().variables?.[0].name === "theirs");
  });
  await button(a, "Live conflict").waitFor();
  assert.deepEqual(disk(), moved("theirs"));
  assert.deepEqual(await draftDocument(a), moved("mine"));
  await a.keyboard.press(shortcut("w"));
  await button(a, "Don't save").click();
  assert.equal(await draft(a), undefined);
  assert.deepEqual(disk(), moved("theirs"));
  await runBound(b);
});

test("a new flow variable is available to bind in the other window", { skip: missing }, async (t) => {
  const { a, b, disk, at } = await pair(t);
  await button(a, "Variable").click();
  await row(b, "x").waitFor();
  await setValue(b, "x", "x");
  await waitFor("new binding", () => typeof at("x").params?.value === "object");
  assert.deepEqual(at("x").params?.value, { var: "x" });
  assert.deepEqual(disk().variables?.at(-1), { name: "x", type: "number", value: 0 });
  await live(b, 2);
});

test("ordinary variable renames still wait for Save", { skip: missing }, async (t) => {
  const before = binding("hold");
  const { a, url, disk, errors } = await windows(t, before);
  await a.goto(url);
  await node(a, "x").waitFor();
  await rename(a, "hold", "changed");
  await a.locator(".pg-flow .dirty").waitFor();
  assert.deepEqual(disk(), before);
  await a.keyboard.press(shortcut("s"));
  await waitFor("ordinary save", () => disk().variables?.[0].name === "changed");
  assert.deepEqual(disk().variables, binding("changed").variables);
  assert.deepEqual(disk().flow.nodes[0].params, { value: { var: "changed" } });
  await a.goto(url);
  await row(a, "changed").waitFor();
  await runBound(a);
  assert.deepEqual(errors, []);
});

test("undo skips a disconnected wire when a peer occupies its input and stays live", { skip: missing }, async (t) => {
  const { a, b, disk, at } = await pair(t);
  await setValue(a, "x", "15");
  await node(b, "x").getByText("15", { exact: true }).waitFor();
  const wire = (p: Page) => p.locator(".pg-flow .wire-hit");
  const point = await wire(a).evaluate((el: SVGPathElement) => {
    const mid = el.getPointAtLength(el.getTotalLength() / 2);
    const matrix = el.getScreenCTM();
    if (!matrix) throw new Error("wire is not visible");
    const pt = new DOMPoint(mid.x, mid.y).matrixTransform(matrix);
    return { x: pt.x, y: pt.y };
  });
  await a.mouse.click(point.x, point.y);
  await a.keyboard.press("Delete");
  await wire(b).waitFor({ state: "detached" });
  await node(b, "y")
    .locator('[data-handleid="y"]')
    .dragTo(node(b, "u").locator('[data-handleid="in"]'), { force: true });
  await wire(a).waitFor();
  const peer = [{ from: ["y", "y"], to: ["u", "in"] }];
  assert.deepEqual(disk().flow.edges, peer);
  await a.keyboard.press(shortcut("z"));
  await waitFor(
    "unrelated undo or conflict",
    async () => at("x").params?.value === 12 || (await button(a, "Live conflict").isVisible()),
  );
  assert.equal(await button(a, "Live conflict").isVisible(), false);
  await live(a, 2);
  assert.equal(await a.locator(".pg-flow .dirty").count(), 0);
  assert.equal(await draft(a), undefined);
  assert.deepEqual(disk().flow.edges, peer);
  await node(b, "x").getByText("12", { exact: true }).waitFor();
  await setValue(b, "y", "88");
  await node(a, "y").getByText("88", { exact: true }).waitFor();
  await a.keyboard.press(shortcut("y"));
  await node(b, "x").getByText("15", { exact: true }).waitFor();
  assert.equal(at("y").params?.value, 88);
  assert.deepEqual(disk().flow.edges, peer);
});

test("hub presence requires the gateway, groups windows by actor and revokes only the intended session", {
  skip: missing,
}, async (t) => {
  const tmp = tempDir("people"),
    cli = path.join(tmp, "paperboat"),
    folder = path.join(tmp, "demo");
  fs.mkdirSync(folder);
  fs.writeFileSync(path.join(folder, "demo.psf"), JSON.stringify(initial));
  const apps = path.join(tmp, "apps.json");
  fs.writeFileSync(
    cli,
    `#!/bin/sh
if [ "$*" = "app list --json" ]; then cat "${apps}"; exit; fi
[ "$*" = "hub list --json" ] || exit 1
echo '${JSON.stringify([{ id: "one", path: folder }])}'
`,
    { mode: 0o755 },
  );
  const web = await port(),
    base = `http://127.0.0.1:${web}`,
    token = "x".repeat(48);
  const child = spawnServer(web, folder, testEnv(tmp, { PAPERBOAT_BIN: cli, PAPERBOAT_GATEWAY_TOKEN: token }));
  t.after(() => stopAll([child]).then(() => removeTemp(tmp)));
  await waitForServer(web);
  const headers = (actor: string) => ({
    "X-Paperboat-Gateway": token,
    "X-Paperboat-Page": "1",
    "X-Paperboat-Hub-Id": "one",
    "X-Paperboat-Session-Id": "s" + actor,
    "X-Paperboat-Person-Id": actor,
    "X-Paperboat-Person-Name": "Alex",
    "X-Paperboat-Person-Color": actor === "a" ? "2" : "3",
    "content-type": "application/json",
  });
  const url = base + "/__paperboat/hub/presence?hub=one";
  const post = (actor: string, window: string, flow = "demo.psf", action = "heartbeat") =>
    fetch(url, { method: "POST", headers: headers(actor), body: JSON.stringify({ window, flow, action }) });
  assert.equal((await fetch(base)).status, 403);
  assert.equal((await fetch(base, { headers: { ...headers("a"), "X-Paperboat-Gateway": "bad" } })).status, 403);
  assert.equal((await fetch(base + "/__paperboat/hub/files?hub=two", { headers: headers("a") })).status, 403);
  const descriptor = { name: "malachite", label: "Malachite", opens: ["md"] };
  for (const installed of [{ path: "/private/app", version: "0.12.0" }, null, true, false]) {
    fs.writeFileSync(
      apps,
      JSON.stringify([
        { ...descriptor, installed },
        { name: "other", installed: true },
      ]),
    );
    const response = await fetch(base + "/__paperboat/hub/apps", { headers: headers("a") });
    assert.equal(response.status, 200);
    assert.deepEqual(await response.json(), [{ ...descriptor, installed: !!installed }]);
  }
  assert.equal((await post("a", "w1")).status, 200);
  assert.equal((await post("b", "w1")).status, 403);
  await post("a", "w2");
  const report = async () =>
    (await (await post("b", "w3", "../hidden.psf")).json()) as {
      participants: { name: string; actor: string; color: number; online: boolean; documents: (string | null)[] }[];
    };
  const first = await report();
  assert.equal(first.participants.filter((p) => p.actor === "a" && p.color === 2).length, 2);
  assert.deepEqual(first.participants.find((p) => p.actor === "b")?.documents, [null]);
  await post("a", "w1", "", "disconnect");
  assert.equal((await report()).participants.filter((p) => !p.online).length, 1);
  await post("a", "w1");
  assert.ok((await report()).participants.every((p) => p.online));
  assert.equal(
    (
      await fetch(base + "/_paperboat/revoke", {
        method: "POST",
        headers: headers("a"),
        body: JSON.stringify({ sessionId: "sa" }),
      })
    ).status,
    200,
  );
  assert.deepEqual(
    (await report()).participants.map((p) => p.actor),
    ["b"],
  );
});

test("Replace keeps the restored station when station lookup is unavailable", { skip: missing }, async (t) => {
  const { a, file, disk } = await ordinary(t, numbered(34));
  await setValue(a, "y", "86");
  const failed = fileReply(a);
  await a.route("**/__paperboat/hub/file?*", (route) => route.fulfill({ status: 500, body: "No space left" }), {
    times: 1,
  });
  await a.keyboard.press(shortcut("s"));
  assert.equal((await failed).status(), 500);
  assert.deepEqual(disk(), numbered(34));
  await a.route("**/__paperboat/station/find?*", (route) =>
    route.fulfill({ json: { missing: { name: "scratchpad" }, looked: [] } }),
  );
  await restoreDraft(a, numbered(86));
  await a.keyboard.press(shortcut("s"));
  const written = fileReply(a);
  await button(a, "Replace").click();
  assert.equal((await written).status(), 200);
  assert.deepEqual(JSON.parse(fs.readFileSync(file, "utf8")), numbered(86));
});
