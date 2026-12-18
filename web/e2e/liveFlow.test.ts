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
const live = (p: Page, count: number) => p.getByText(`Live · ${count} · saved`, { exact: true }).waitFor();
async function open(p: Page, url: string) {
  await p.goto(url);
  await node(p, "n").waitFor();
  await p.waitForTimeout(500); // let the opening fit finish
  await p.getByRole("button", { name: "Edit live", exact: true }).click();
}
async function move(p: Page, id: string, dx: number) {
  const box = await node(p, id).locator(".plate").boundingBox();
  assert.ok(box);
  const x = box.x + box.width / 2,
    y = box.y + box.height / 2;
  await p.mouse.move(x, y);
  await p.mouse.down();
  await p.mouse.move(x + dx, y, { steps: 6 });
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

async function windows(t: TestContext, seed: StationFlow) {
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
  return { a, b, file, disk, at, url, errors, fresh, web, second, base, headers, server, kids, folder, other, env };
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
    await a.keyboard.press("Control+z");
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

    await a.keyboard.press("Control+r");
    await a.locator(".run-status.status-done").waitFor();
    assert.equal(await b.locator(".run-status.status-done").count(), 0);
    await b.keyboard.press("Control+r");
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
    await a.keyboard.press("Control+z");
    await waitFor("undo unsent move", () => positionX("d") === displayX);
    await a.keyboard.press("Control+z");
    await waitFor("undo once after the dropped acknowledgement", () => positionX("n") === wasX);
    await a.keyboard.press("Control+z");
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
    await c.keyboard.press("Control+w");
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
const button = (p: Page, name: string) => p.getByRole("button", { name, exact: true });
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
        if (/Live · \d+ · saved/.test(document.body.textContent ?? "")) document.body.dataset.saidSaved = "yes";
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
  await b.keyboard.press("Control+z");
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
  await button(a, "Live · 2 · saved").waitFor({ timeout: 20000 });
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
  await p.keyboard.press("Control+r");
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
  await p.keyboard.press("Control+r");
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
        await a.keyboard.press("Control+s");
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
          ["Control+z", "hold", before],
          ["Control+y", "changed", after],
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

test("a linked instance sees its other parameters, leaves its source alone and follows undo", {
  skip: missing,
}, async (t) => {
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
    const doc = masked(name, false);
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
  const before = linked("hold");
  const { a, b, disk, folder } = await pair(t, before, subsystem);
  assert.deepEqual(await displays(a), ["52", "53"]);
  await rename(a, "hold", "changed");
  await row(b, "changed").waitFor();
  assert.deepEqual(disk(), linked("changed"));
  assert.deepEqual(await displays(b), ["52", "53"]);
  await a.keyboard.press("Control+z");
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
    ["Control+z", "hold", before],
    ["Control+y", "changed", after],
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
  await a.keyboard.press("Control+w");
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
  await a.keyboard.press("Control+s");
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
  await a.keyboard.press("Control+z");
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
  await a.keyboard.press("Control+y");
  await node(b, "x").getByText("15", { exact: true }).waitFor();
  assert.equal(at("y").params?.value, 88);
  assert.deepEqual(disk().flow.edges, peer);
});
