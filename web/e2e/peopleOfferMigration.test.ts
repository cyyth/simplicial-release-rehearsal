// Real Chromium integration of the app adapter against the exact installable kit APIs.
// The small server stands in for local and mounted gateway routes, including an explicit denied install in shared mode.
import assert from "node:assert/strict";
import { createServer } from "node:http";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { test } from "node:test";
import { build } from "esbuild";
import { chromium, type Browser } from "playwright-core";
import { findBrowser } from "./browser.ts";

type Counts = { open: number; install: number; poll: number; examples: number; plan: number };
const counts = (): Counts => ({ open: 0, install: 0, poll: 0, examples: 0, plan: 0 });

function json(response: import("node:http").ServerResponse, status: number, value: unknown) {
  response.writeHead(status, { "content-type": "application/json" });
  response.end(JSON.stringify(value));
}

test("local People and mounted shared People use the kit menu; example retries stay ordered and scoped", {
  timeout: 90_000,
  skip: !findBrowser(),
}, async () => {
  const scratch = fs.mkdtempSync(path.join(os.tmpdir(), "sim-ui-mig-"));
  const bundle = path.join(scratch, "fixture.js");
  const entry = path.resolve(import.meta.dirname, "peopleOfferMigrationFixture.tsx");
  await build({
    entryPoints: [entry],
    bundle: true,
    format: "iife",
    platform: "browser",
    target: "es2022",
    outfile: bundle,
    jsx: "automatic",
    define: { __DOCS__: JSON.stringify("next") },
    loader: { ".css": "empty", ".woff2": "empty", ".woff": "empty", ".ttf": "empty" },
    logLevel: "silent",
  });

  const state = { local: counts(), shared: counts() };
  const server = createServer((request, response) => {
    const url = new URL(request.url ?? "/", "http://127.0.0.1");
    const shared = url.pathname.startsWith("/h/demo/simplicial");
    const mode = shared ? "shared" : "local";
    const route = shared ? url.pathname.slice("/h/demo/simplicial".length) || "/" : url.pathname;
    if (route === "/fixture.js") {
      response.writeHead(200, { "content-type": "text/javascript" });
      response.end(fs.readFileSync(bundle));
      return;
    }
    if (route === "/local" || (shared && route === "/")) {
      const base = shared ? "/h/demo/simplicial" : "";
      response.writeHead(200, { "content-type": "text/html" });
      response.end(
        '<!doctype html><html data-mode="' +
          mode +
          '" data-guest="' +
          (shared ? "1" : "0") +
          '" data-base="' +
          base +
          '"><body><div id="root"></div><script src="/fixture.js"></script></body></html>',
      );
      return;
    }
    const current = state[mode];
    if (route === "/__paperboat/package/plan") {
      current.plan++;
      json(response, 200, {});
      return;
    }
    if (route === "/__paperboat/example/open") {
      current.open++;
      if (shared || current.open <= 2) {
        json(response, 409, {
          error: "package is not installed",
          install: { package: "demo-kit", version: "0.1.0", command: "paperboat package install demo-kit" },
        });
      } else if (current.open === 3) {
        response.writeHead(503, { "content-type": "text/plain" });
        response.end("station busy");
      } else {
        json(response, 200, { opened: true });
      }
      return;
    }
    if (route === "/__paperboat/package/install") {
      if (url.searchParams.has("id")) {
        current.poll++;
        json(response, 200, { state: "done", line: "installed", error: "", installed: 1 });
      } else {
        current.install++;
        if (shared) {
          response.writeHead(403, { "content-type": "text/plain" });
          response.end("install denied by hub permissions");
        } else if (current.install === 1) {
          response.writeHead(503, { "content-type": "text/plain" });
          response.end("registry unavailable");
        } else {
          json(response, 200, { id: 41 });
        }
      }
      return;
    }
    if (route === "/__paperboat/examples") {
      current.examples++;
      json(response, 200, []);
      return;
    }
    response.writeHead(404, { "content-type": "text/plain" });
    response.end("not found");
  });

  await new Promise<void>((resolve, reject) => {
    server.once("error", reject);
    server.listen(Number(process.env.SIMPLICIAL_E2E_PORT ?? 0), "127.0.0.1", resolve);
  });
  const address = server.address();
  assert.ok(address && typeof address !== "string");
  const base = "http://127.0.0.1:" + address.port;
  const browserCommand = findBrowser();
  assert.ok(browserCommand);
  let browser: Browser | undefined;
  try {
    browser = await chromium.launch({
      executablePath: browserCommand[0],
      args: browserCommand[1],
      headless: !process.env.DISPLAY,
      env: { ...process.env, NO_AT_BRIDGE: "1" },
    });
    assert.ok(browser);
    const context = await browser.newContext({
      viewport: { width: 1200, height: 800 },
      reducedMotion: "reduce",
    });
    const page = await context.newPage();

    const checkPeople = async (url: string, guest: string) => {
      await page.goto(url);
      assert.equal(await page.locator("html").getAttribute("data-guest"), guest);
      const trigger = page.getByRole("button", { name: "People" });
      assert.equal(await trigger.locator(".pb-person").count(), 4);
      assert.match(await trigger.innerText(), /\+2/);
      await trigger.click();
      const items = page.getByRole("menuitem");
      assert.equal(await items.count(), 7, "the menu keeps every file location while grouping six people");
      const disconnected = items.filter({ hasText: "Disconnected" }).first();
      assert.equal(await disconnected.getAttribute("aria-disabled"), "true");
      await items.filter({ hasText: "here.psf" }).first().click();
      assert.equal(await page.getByTestId("opened").innerText(), "here.psf");
    };

    await checkPeople(base + "/local", "0");
    await page.getByRole("button", { name: "Offer example" }).click();
    await page.getByRole("heading", { name: "Open demo?" }).waitFor();
    await page.getByRole("button", { name: "Cancel" }).click();
    assert.equal(state.local.install, 0, "Cancel before acceptance makes no install request");

    await page.getByRole("button", { name: "Offer example" }).click();
    await page.getByRole("heading", { name: "Open demo?" }).waitFor();
    await page.getByRole("button", { name: "Install and open" }).click();
    await page.getByRole("alert").waitFor();
    assert.match(await page.getByRole("alert").innerText(), /Install failed: registry unavailable/);
    assert.equal(state.local.open, 2);
    assert.equal(state.local.install, 1);

    await page.getByRole("button", { name: "Install and open" }).click();
    await page.getByRole("alert").filter({ hasText: "Installed, but the example could not open" }).waitFor();
    assert.match(await page.getByRole("alert").innerText(), /station busy/);
    assert.equal(state.local.install, 2);
    assert.equal(state.local.poll, 1);
    assert.equal(state.local.examples, 1);
    assert.equal(state.local.open, 3);

    await page.getByRole("button", { name: "Open example" }).click();
    await page.getByRole("heading", { name: "Open demo?" }).waitFor({ state: "detached" });
    assert.equal(state.local.install, 2, "an open retry does not install twice");
    assert.equal(state.local.open, 4);

    await checkPeople(base + "/h/demo/simplicial/", "1");
    await page.getByRole("button", { name: "Offer example" }).click();
    await page.getByRole("heading", { name: "Open demo?" }).waitFor();
    await page.getByRole("button", { name: "Install and open" }).click();
    await page.getByRole("alert").waitFor();
    assert.match(await page.getByRole("alert").innerText(), /install denied by hub permissions/);
    assert.equal(state.shared.install, 1);
    assert.equal(state.shared.open, 1, "the denied shared install never proceeds to open");
    assert.equal(state.shared.examples, 0);
    await context.close();
  } finally {
    await browser?.close();
    await new Promise<void>((resolve) => server.close(() => resolve()));
    fs.rmSync(scratch, { recursive: true, force: true });
  }
});
