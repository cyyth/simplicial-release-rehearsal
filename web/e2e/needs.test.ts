// End to end (paperboat#259, P7, #282): a flow whose linked .pss records toolkits this computer hasn't. Opening it
// shows the kit's NeedsNotice at the top of the bay, from `paperboat package check` (a stand-in CLI here): a row per
// toolkit, with the file's lost blocks it brings, and the one key that fits. A refused install says the CLI's words
// and its Details are in the Console; installing again works, ticks the row and restarts the station; Find in
// Packages… opens the Launcher's Packages page; × hides the line until the file opens again. A check the CLI refuses (a
// range it can't read refuses the whole list, #330) still shows the notice, each row in the CLI's words. An install goes
// on in the background: the row shows the CLI's latest line meanwhile.
import assert from "node:assert/strict";
import fs from "node:fs";
import path from "node:path";
import { test } from "node:test";
import { missing, startApp, tempDir, testEnv, waitFor } from "./harness.ts";

const PSS = {
  paperboat: 1,
  kind: "subsystem",
  name: "lift-control",
  toolkits: [
    { name: "control", version: "^0.3.1" },
    { name: "vision", version: "^0.1.0" },
  ],
  flow: {
    nodes: [
      { id: "in1", type: "inport", pos: [0, 0] },
      { id: "k", type: "lqr", pos: [120, 0] },
      { id: "cam", type: "camera", pos: [120, 80] },
      { id: "out1", type: "outport", pos: [240, 0] },
    ],
    edges: [
      { from: ["in1", "y"], to: ["k", "u"] },
      { from: ["k", "y"], to: ["out1", "u"] },
    ],
  },
};
const FLOW = {
  paperboat: 1,
  station: { name: "scratchpad" },
  flow: {
    nodes: [],
    edges: [],
    groups: [{ id: "lift", kind: "subsystem", nodes: [], pos: [0, 0], source: { path: "lift-control.pss" } }],
  },
};
const row = (name: string, more: object) => ({
  kind: "toolkit",
  name,
  range: "",
  state: "missing",
  have: null,
  from: null,
  install: null,
  ...more,
});

test("a .pss's needs: the notice, a refused install and its Details, an install that restarts the station, Find in Packages…, hidden", {
  skip: missing,
  timeout: 180_000,
}, async () => {
  const tmp = tempDir("needs");
  const folder = path.join(tmp, "flows");
  fs.mkdirSync(folder);
  fs.writeFileSync(path.join(folder, "lift.psf"), JSON.stringify(FLOW));
  fs.writeFileSync(path.join(folder, "lift-control.pss"), JSON.stringify(PSS));
  // the stand-in CLI: check answers control missing (0.3.1 fits) and vision in no index; the first install is
  // refused, the second says its line and goes in once the test lets it (the release file: never a window of a fixed
  // length the page's polls must fall in, which a loaded CI runner missed); what it is asked is kept
  const cli = path.join(tmp, "paperboat"),
    said = path.join(tmp, "said"),
    tries = path.join(tmp, "tries"),
    release = path.join(tmp, "release");
  const rows = [
    row("control", { range: "^0.3.1", install: { package: "control", version: "0.3.1", update: false } }),
    row("vision", { range: "^0.1.0", state: "unknown" }),
  ];
  // what paperboat lists: the blocks a toolkit brings, which the notice names on its row
  const list = JSON.stringify([
    { name: "base", kind: "base", commits: {} },
    { name: "control", kind: "optional", blocks: ["lqr"], commits: {} },
  ]);
  fs.writeFileSync(
    cli,
    `#!/bin/sh\nprintf '%s\\n' "$*" >> ${said}\ncase "$1 $2" in\n` +
      `  "toolkit list") echo '${list}'; exit 0 ;;\n` +
      `  "package check") echo '${JSON.stringify(rows)}'; exit 0 ;;\n` +
      `  "package install") echo x >> ${tries}; [ "$(wc -l < ${tries})" -gt 1 ] && { echo "building control 0.3.1"; i=0; while [ ! -e ${release} ] && [ $i -lt 600 ]; do sleep 0.1; i=$((i+1)); done; exit 0; }; echo "control can't be installed: ControlSystems 1.10 needs Polynomials 4" >&2; echo "you have 3.2 (from mpc)" >&2; exit 1 ;;\n` +
      `  "launcher --page") exit 0 ;;\nesac\nexit 1\n`,
    { mode: 0o755 },
  );
  const env = testEnv(tmp, { PAPERBOAT_BIN: cli });
  const app = await startApp(tmp, { folder, env });
  const { page } = app;
  const asked = () => (fs.existsSync(said) ? fs.readFileSync(said, "utf8") : "");
  try {
    const { cmd, run, until, click } = page;
    await cmd("Page.navigate", { url: app.url("lift.psf") });
    // SIMPLICIAL_E2E_SHOTS=<folder>: the notice as the mockup shows it, light and dark, to compare
    const shot = async (what: string) => {
      if (!process.env.SIMPLICIAL_E2E_SHOTS) return;
      for (const scheme of ["light", "dark"]) {
        await cmd("Emulation.setEmulatedMedia", { features: [{ name: "prefers-color-scheme", value: scheme }] });
        await page.settled(); // the theme's cross-fade
        const { result } = (await cmd("Page.captureScreenshot", { format: "png" })) as { result?: { data?: string } };
        fs.writeFileSync(
          path.join(process.env.SIMPLICIAL_E2E_SHOTS, `needs-${what}${scheme === "dark" ? "-dark" : ""}.png`),
          Buffer.from(result?.data ?? "", "base64"),
        );
      }
      await cmd("Emulation.setEmulatedMedia", { features: [{ name: "prefers-color-scheme", value: "light" }] });
    };
    const notice = `document.querySelector(".needs-notice")`;
    await until("the notice", notice, 40000);
    await page.settled();
    await shot("notice");
    assert.equal(await run<string>(`${notice}.getAttribute("aria-label")`), "lift-control.pss needs 2 packages.");
    assert.match(
      await run<string>(`${notice}.textContent`),
      /Their blocks stay as lost blocks until they are installed; installing restarts the station/,
    );
    const rowText = (n: string) =>
      run<string>(`document.querySelector('.needs-row[data-need="${n}"]')?.textContent ?? ""`);
    assert.match(await rowText("control"), /toolkit · its block lqr/);
    assert.match(await rowText("control"), /isn't installed: package control 0\.3\.1 fits/);
    assert.match(await rowText("vision"), /isn't in any index you have/);
    assert.match(
      asked(),
      /package check --needs \[\{"kind":"toolkit","name":"control","range":"\^0\.3\.1"\},\{"kind":"toolkit","name":"vision","range":"\^0\.1\.0"\}\] --json/,
    );

    // refused: the CLI's words on the row, nothing changed, and all of it in the Console
    await click('.needs-row[data-need="control"] button', "Install control 0.3.1");
    await until("the refusal", `document.querySelector('.needs-row[data-need="control"].failed')`, 20000);
    assert.match(
      await rowText("control"),
      /can't be installed · ControlSystems 1\.10 needs Polynomials 4; you have 3\.2 \(from mpc\) · nothing was changed/,
    );
    await shot("refused");
    await click('.needs-row[data-need="control"] button', "Details");
    await until(
      "the Console with its words",
      `document.querySelector('[aria-label="Console"]')?.textContent.includes("you have 3.2 (from mpc)")`,
    );

    // Find in Packages…: the Launcher, on its Packages page
    await click('.needs-row[data-need="vision"] button', "Find in Packages");
    await waitFor("the Launcher asked for", () => asked().includes("launcher --page toolkits"), 4000);

    // × hides it; opening the file again shows it again (the station's restart of an install reopens it too)
    await click('.needs-notice button[aria-label="Hide until the file opens again"]');
    await until("the notice hidden", `!${notice}`);
    await cmd("Page.navigate", { url: "about:blank" });
    await cmd("Page.navigate", { url: app.url("lift.psf") });
    await until("the notice again", notice, 40000);

    // installed: in the background, the CLI's latest line on the row while it works (review of #323); then the row
    // ticks and says the station restarts. What the row says is kept as it changes, in the page: "installed" lasts
    // only until the restarted station's check, which a poll from here can miss
    await run(`(() => { window.__said = []; new MutationObserver(() => { const t = document.querySelector('.needs-row[data-need="control"] .needs-why')?.textContent;
      if (t && window.__said.at(-1) !== t) window.__said.push(t); }).observe(document.body, { childList: true, subtree: true, characterData: true }); })()`);
    await click('.needs-row[data-need="control"] button', "Install control 0.3.1");
    await until(
      "its progress",
      `document.querySelector('.needs-row[data-need="control"]')?.textContent.includes("installing control 0.3.1: building control 0.3.1")`,
      20000,
    );
    fs.writeFileSync(release, "");
    await until(
      "installed",
      `window.__said.some((t) => t.includes("installed 0.3.1 · restarting the station"))`,
      20000,
    );
    const shown = await run<string[]>("window.__said");
    const working = shown.indexOf("installing control 0.3.1: building control 0.3.1"),
      done = shown.findIndex((t) => t.includes("installed 0.3.1"));
    assert.ok(working >= 0 && working < done, shown.join(" | "));
    await shot("installed");
    assert.match(asked(), /package install control@0\.3\.1\n.*package install control@0\.3\.1/s);
  } finally {
    fs.writeFileSync(release, ""); // a held install ends, so its server stops with the rest
    await app.stop();
  }
});

test("a .pss's needs the CLI refuses to check (a range it can't read, #330): the notice, every row failed in its words, Details", {
  skip: missing,
  timeout: 120_000,
}, async () => {
  const tmp = tempDir("needs-refused");
  const folder = path.join(tmp, "flows");
  fs.mkdirSync(folder);
  fs.writeFileSync(path.join(folder, "lift.psf"), JSON.stringify(FLOW));
  fs.writeFileSync(
    path.join(folder, "lift-control.pss"),
    JSON.stringify({
      ...PSS,
      toolkits: [
        { name: "control", version: "^0.3.1" },
        { name: "meshop", version: "^0.1" },
      ],
    }),
  );
  // the stand-in CLI refuses the list as paperboat's does (src/cli/main.cpp package_check: exit 2, one line)
  const cli = path.join(tmp, "paperboat");
  fs.writeFileSync(
    cli,
    `#!/bin/sh\ncase "$1 $2" in\n  "package check") echo "paperboat: meshop: '^0.1' isn't a range Paperboat reads" >&2; exit 2 ;;\nesac\nexit 1\n`,
    { mode: 0o755 },
  );
  const env = testEnv(tmp, { PAPERBOAT_BIN: cli });
  const app = await startApp(tmp, { folder, env });
  const { page } = app;
  try {
    const { cmd, run, until, click } = page;
    await cmd("Page.navigate", { url: app.url("lift.psf") });
    const notice = `document.querySelector(".needs-notice")`;
    await until("the notice", notice, 40000);
    assert.equal(await run<string>(`${notice}.getAttribute("aria-label")`), "lift-control.pss needs 2 packages.");
    assert.match(await run<string>(`${notice}.textContent`), /Paperboat couldn't check them, so nothing is offered/);
    const rowText = (n: string) =>
      run<string>(`document.querySelector('.needs-row[data-need="${n}"].failed')?.textContent ?? ""`);
    for (const n of ["control", "meshop"])
      assert.match(await rowText(n), /couldn't be checked · meshop: '\^0\.1' isn't a range Paperboat reads/);
    assert.equal(
      await run<number>(
        `[...document.querySelectorAll(".needs-notice button")].filter((b) => /^(Install|Update|Find)/.test(b.textContent.trim())).length`,
      ),
      0,
    ); // nothing offered
    await click('.needs-row[data-need="meshop"] button', "Details");
    await until(
      "the Console with its words",
      `document.querySelector('[aria-label="Console"]')?.textContent.includes("isn't a range Paperboat reads")`,
    );
  } finally {
    await app.stop();
  }
});
