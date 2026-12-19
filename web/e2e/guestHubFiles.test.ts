import assert from "node:assert/strict";
import fs from "node:fs";
import path from "node:path";
import { test } from "node:test";
import { chromium } from "playwright-core";
import {
  browser,
  missing,
  port,
  removeTemp,
  spawnServer,
  stopAll,
  tempDir,
  testEnv,
  waitForServer,
} from "./harness.ts";

test("the shared hub Files key toggles its tree and gets Escape focus", { skip: missing, timeout: 90000 }, async () => {
  const tmp = tempDir("guest-hub-files"),
    folder = path.join(tmp, "hub"),
    cli = path.join(tmp, "paperboat");
  fs.mkdirSync(path.join(folder, "packages"), { recursive: true });
  fs.writeFileSync(
    path.join(folder, "one.psf"),
    `${JSON.stringify({ paperboat: 1, station: { name: "scratchpad" }, flow: { nodes: [], edges: [] } })}\n`,
  );
  const hubs = JSON.stringify([{ id: "one", name: "Shared hub", path: folder }]);
  fs.writeFileSync(
    cli,
    `#!/bin/sh
case "$1 $2" in
  "hub list --json") echo '${hubs}';;
  "settings --json") echo '{}';;
  "app list") echo '[]';;
  *) exit 1;;
esac
`,
    { mode: 0o755 },
  );
  const web = await port(),
    token = "x".repeat(48),
    env = testEnv(tmp, { PAPERBOAT_BIN: cli });
  const kids = [spawnServer(web, folder, { ...env, PAPERBOAT_GATEWAY_TOKEN: token })];
  let chrome: Awaited<ReturnType<typeof chromium.launch>> | undefined;
  try {
    await waitForServer(web);
    const [bin, args] = browser()!;
    chrome = await chromium.launch({ executablePath: bin, args });
    const headers = {
      "X-Paperboat-Gateway": token,
      "X-Paperboat-Hub-Id": "one",
      "X-Paperboat-Hub-Name": "Shared hub",
      "X-Paperboat-Session-Id": "guest-files-test",
      "X-Paperboat-Person-Id": "guest-files-test",
      "X-Paperboat-Person-Name": "Test guest",
      "X-Paperboat-Page": "1",
    };
    const context = await chrome.newContext({ extraHTTPHeaders: headers, viewport: { width: 1440, height: 900 } });
    try {
      const page = await context.newPage();
      await page.goto(`http://127.0.0.1:${web}/?open=one%3Aone.psf&nostation=1`);
      const well = page.locator(".ws-well");
      await well.waitFor();
      assert.equal(await page.locator(".ws-files").count(), 0, "guests use the well as their Files key");

      await well.click();
      await page.locator(".hub-fly .file-row").first().waitFor();
      await well.click();
      await page.locator(".hub-fly").waitFor({ state: "detached" });

      await well.click();
      await page.locator(".hub-fly .file-row").first().waitFor();
      await page.keyboard.press("Escape");
      await page.locator(".hub-fly").waitFor({ state: "detached" });
      await page.waitForFunction(() => document.activeElement?.classList.contains("ws-well"));
      assert.match(
        String(await page.evaluate(() => (document.activeElement as HTMLElement)?.className)),
        /\bws-well\b/,
      );
    } finally {
      await context.close();
    }
  } finally {
    await chrome?.close();
    await stopAll(kids);
    removeTemp(tmp);
  }
});
