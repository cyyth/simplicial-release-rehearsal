// The e2e's browser (web/e2e/browser.ts): CHROME, else a chromium on PATH, else on macOS the Chrome or Chromium app,
// which is never on PATH there (#372).
import assert from "node:assert/strict";
import { test } from "node:test";
import { findBrowser, type Machine } from "../e2e/browser.ts";

const CHROME = "/Applications/Google Chrome.app/Contents/MacOS/Google Chrome";
const mac = (files: string[], env: NodeJS.ProcessEnv = { PATH: "/usr/bin:/bin" }): Machine => ({
  env,
  platform: "darwin",
  home: "/Users/me",
  exists: (p) => files.includes(p),
});

test("the e2e find Chrome on macOS, in /Applications or ~/Applications, with nothing on PATH", () => {
  assert.deepEqual(findBrowser(mac([CHROME])), [CHROME, []]);
  const mine = "/Users/me/Applications/Chromium.app/Contents/MacOS/Chromium";
  assert.deepEqual(findBrowser(mac([mine])), [mine, []]);
  assert.equal(findBrowser(mac([])), null);
});

test("CHROME, then a chromium on PATH, come before macOS's apps; Linux never looks for them", () => {
  assert.deepEqual(findBrowser(mac([CHROME], { PATH: "/usr/bin", CHROME: "/opt/chrome" })), ["/opt/chrome", []]);
  assert.deepEqual(findBrowser(mac([CHROME, "/opt/bin/chromium"], { PATH: "/opt/bin" })), ["/opt/bin/chromium", []]);
  assert.equal(findBrowser({ ...mac([CHROME]), platform: "linux" }), null);
});

test("Playwright gets the full executable path on Linux with or without a CHROME command", () => {
  const linux: Machine = {
    ...mac(["/opt/bin/chromium", "/usr/bin/chromium", "/usr/bin/google-chrome"], { PATH: "/opt/bin:/usr/bin" }),
    platform: "linux",
  };
  assert.deepEqual(findBrowser(linux), ["/opt/bin/chromium", []]);
  linux.env.CHROME = "google-chrome";
  assert.deepEqual(findBrowser(linux), ["/usr/bin/google-chrome", []]);
});
