// The installed suite test runs with SIMPLICIAL_SHARE_GATEWAY set to the
// gateway bundle and the matching apps in the sandbox's Paperboat home.
import assert from "node:assert/strict";
import { spawn } from "node:child_process";
import { once } from "node:events";
import fs from "node:fs";
import path from "node:path";
import { test } from "node:test";
import { pathToFileURL } from "node:url";
import { chromium } from "playwright-core";
import { browser, port, tempDir, removeTemp, waitFor } from "./harness.ts";
import { shortcut } from "./shortcuts.ts";

if (process.env.SIMPLICIAL_E2E_TMP) process.env.TMPDIR = process.env.SIMPLICIAL_E2E_TMP;
const gateway = process.env.SIMPLICIAL_SHARE_GATEWAY;
test("a shared scratchpad joins the saved flow, shows peers and saves the Board", {
  skip: !gateway || !browser(),
  timeout: 100000,
}, async (t) => {
  const root = tempDir("shared-flow"),
    id = crypto.randomUUID();
  const home = process.env.PAPERBOAT_HOME!;
  const codes = await import(pathToFileURL(path.join(home, "apps/malachite/server/shareCode.ts")).href);
  fs.mkdirSync(path.join(root, ".paperboat"));
  fs.writeFileSync(path.join(root, ".paperboat/hub.toml"), `schema = 3\nid = "${id}"\nname = "Lab"\n`);
  const registry = path.join(home, "hubs.toml");
  const entry = `\n[[hub]]\nid = "${id}"\npath = ${JSON.stringify(root)}\nplace = "local"\n`;
  fs.appendFileSync(registry, entry);
  const web = await port();
  const url = `http://127.0.0.1:${web}/h/${id}/simplicial/`;
  const disk = path.join(root, "shared.psf");
  const child = spawn(process.execPath, [gateway!, root], {
    env: { ...process.env, PAPERBOAT_SHARE_PORT: String(web) },
    stdio: ["ignore", "ignore", "inherit"],
  });
  const exit = once(child, "exit");
  const [bin, args] = browser()!;
  const chrome = await chromium.launch({ executablePath: bin, args });
  t.after(async () => {
    await chrome.close();
    if (child.exitCode === null) child.kill();
    await exit;
    fs.rmSync(codes.codeFile(root), { force: true });
    fs.writeFileSync(registry, fs.readFileSync(registry, "utf8").replace(entry, ""));
    removeTemp(root);
  });
  await waitFor("gateway", async () => (await fetch(url)).status === 401);
  const login = async (name: string) => {
    const p = await (await chrome.newContext({ viewport: { width: 1350, height: 860 } })).newPage();
    await p.goto(url);
    await p.locator("input[name=name]").fill(name);
    await p.locator("input[name=code]").fill(codes.readCode(root));
    await p.locator("input[name=code]").press("Enter");
    await p.locator(".ws-well").waitFor();
    return p;
  };
  const a = await login("Ada");
  await a.keyboard.press(shortcut("k"));
  await a.locator(".search-box input").fill("scratchpad");
  await a.getByRole("option", { name: /Station: scratchpad/ }).waitFor();
  await a.keyboard.press("Escape");
  await a.keyboard.press(shortcut("Shift+s"));
  await a.getByLabel("File name", { exact: true }).fill("shared");
  await a.getByRole("button", { name: "Save", exact: true }).click();
  await a.getByText("Live · saved", { exact: true }).waitFor();
  assert.equal(JSON.parse(fs.readFileSync(disk, "utf8")).station.name, "scratchpad");
  const b = await login("Bo");
  await b.locator(".ws-well").click();
  await b.locator(".hub-fly .file-row").filter({ hasText: "shared.psf" }).click();
  await b.getByText("Live · saved", { exact: true }).waitFor();
  assert.equal(await b.getByText("Edit live", { exact: true }).count(), 0);
  const extraPeers: Awaited<ReturnType<typeof login>>[] = [];
  for (const name of ["Cy", "Dee", "Eli", "Flo"]) extraPeers.push(await login(name));
  for (const peer of extraPeers) {
    await peer.locator(".ws-well").click();
    await peer.locator(".hub-fly .file-row").filter({ hasText: "shared.psf" }).click();
    await peer.getByText("Live · saved", { exact: true }).waitFor();
  }
  const people = a.getByRole("button", { name: "People" });
  await waitFor(
    "the shared People menu's four visible discs and one-person overflow",
    async () => (await people.locator(".pb-person").count()) === 4 && (await people.innerText()).includes("+1"),
  );
  await people.click();
  const menuItems = a.getByRole("menuitem");
  assert.ok((await menuItems.count()) > 5, "the menu keeps all visible file locations");
  assert.ok((await menuItems.filter({ hasText: "shared.psf" }).count()) > 0, "a file destination remains accessible");
  await a.keyboard.press("Escape");
  assert.equal(extraPeers.length, 4);
  await a.bringToFront();
  const node = a.locator(".react-flow__node").first();
  await node.click();
  await node.hover();
  await b.locator(".flow-peer-pointer").getByText("Ada").waitFor();
  assert.equal(
    await b.locator(".flow-peer-selection").first().getAttribute("data-block"),
    await node.getAttribute("data-id"),
  );
  assert.equal(await b.locator(".react-flow__node.selected").count(), 0);
  for (const p of [a, b]) await p.keyboard.press("Alt+3");
  await a.getByRole("button", { name: "Arrange", exact: true }).last().click();
  await a.locator(".board-cell").first().focus();
  await a.keyboard.press("ArrowDown");
  await waitFor(
    "peer sees the Board move",
    async () =>
      (await b
        .locator(".board-cell")
        .first()
        .evaluate((e) => getComputedStyle(e).gridRowStart)) === "2",
  );
  await a.getByTitle("3 × 3 cells", { exact: true }).last().click();
  const wide = async () =>
    (await b
      .locator(".board-cell")
      .first()
      .evaluate((e) => getComputedStyle(e).gridColumnEnd)) === "span 3";
  await waitFor("peer sees the Board resize", wide);
  assert.equal(JSON.parse(fs.readFileSync(disk, "utf8")).board.instruments[0].size, "xlarge");
  await b.reload();
  await b.getByText("Live · saved", { exact: true }).waitFor();
  await b.keyboard.press("Alt+3");
  await waitFor("size after reopen", wide);
});
