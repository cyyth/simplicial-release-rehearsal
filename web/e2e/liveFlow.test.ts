import assert from "node:assert/strict";
import fs from "node:fs";
import path from "node:path";
import { test } from "node:test";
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

test("two windows on a saved hub flow share edits through the page server", {
  skip: missing,
  timeout: 180000,
}, async (t) => {
  const tmp = tempDir("live");
  const folder = path.join(tmp, "one"),
    other = path.join(tmp, "two");
  const file = path.join(folder, "same.psf");
  for (const dir of [folder, other]) {
    fs.mkdirSync(dir);
    fs.writeFileSync(path.join(dir, "same.psf"), JSON.stringify(initial));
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
    malformed.steps = [{ before: disk().flow, after: { ...disk().flow, nodes: [] } }];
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
