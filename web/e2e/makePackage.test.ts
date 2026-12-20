// End to end (paperboat#259, P7, #282): Make a package from these…. In Show files, Ctrl click two .pss files, then the
// menu on one of them offers Make a package from these… with "2 files"; the kit's dialog shows each file and what takes
// it (`package make --dry-run`), what it becomes (mytools/level-controller, mytools/tank) and what it needs (the files'
// own toolkits). A name you have a package of already is warned of (the dry run's `installed`), and Add files… lists the folder's
// other files something takes, unticked. Make package runs `package make`, then `package install --from` it, and one
// toast says how it went. The
// real engine and page in a headless Chromium over CDP; a stand-in CLI. `npm run e2e` (SIMPLICIAL_BUILD=<engine build>).
import assert from "node:assert/strict";
import fs from "node:fs";
import path from "node:path";
import { test } from "node:test";
import { missing, startApp, tempDir, testEnv } from "./harness.ts";
import { shortcutModifier } from "./shortcuts.ts";

test("Make a package from these…: two .pss chosen in Show files, made into a folder and installed", {
  skip: missing,
  timeout: 180_000,
}, async () => {
  const tmp = tempDir("make");
  const folder = path.join(tmp, "lab"),
    out = path.join(tmp, "out"),
    cli = path.join(tmp, "paperboat"),
    said = path.join(tmp, "said");
  fs.mkdirSync(path.join(folder, "lib"), { recursive: true });
  fs.mkdirSync(path.join(out, "mytools"), { recursive: true });
  fs.writeFileSync(path.join(out, "mytools", "paperboat-package.toml"), "paperboat-package = 1\n");
  fs.writeFileSync(
    path.join(folder, "loop.psf"),
    `${JSON.stringify({ paperboat: 1, station: { name: "scratchpad" }, flow: { nodes: [], edges: [] } }, null, 2)}\n`,
  );
  const pss = (name: string, toolkits: object[]) =>
    JSON.stringify({ paperboat: 1, kind: "subsystem", name, flow: { nodes: [], edges: [] }, toolkits });
  fs.writeFileSync(
    path.join(folder, "lib", "level-controller.pss"),
    pss("level-controller", [{ name: "control", version: "^0.3.1" }]),
  );
  fs.writeFileSync(path.join(folder, "lib", "tank.pss"), pss("tank", []));
  fs.mkdirSync(path.join(folder, "src"));
  fs.writeFileSync(path.join(folder, "src", "fit.jl"), "module Fit end\n");
  fs.writeFileSync(path.join(folder, "notes.txt"), "notes\n");
  // the stand-in CLI: what make --dry-run says of the files it is given, the make itself, the install
  fs.writeFileSync(
    cli,
    `#!/usr/bin/env node
const fs = require("node:fs");
const a = process.argv.slice(2);
fs.appendFileSync(${JSON.stringify(said)}, a.join(" ") + "\\n");
const w = a.slice(0, 2).join(" ");
if (w === "app list") console.log('[{"name":"simplicial","label":"Simplicial","installed":{},"opens":["psf","pst"]}]');
else if (w === "session list") console.log("[]");
else if (w === "package make") {
  const files = a.filter((x) => x.endsWith(".pss"));
  const takes = (f) => f.endsWith(".pss") ? { kind: "subsystem-library", label: "Subsystems", by: "app simplicial" }
    : f.endsWith(".jl") ? { kind: "julia-package", label: "Julia package", by: "runtime julia" } : { kind: null, label: null, by: null };
  if (a.includes("--dry-run")) console.log(JSON.stringify({ name: a[2], folder: "/x/" + a[2],
    files: a.slice(3).filter((x) => x.startsWith("/")).map((f) => ({ file: f, ...takes(f) })),
    addons: files.length ? [{ kind: "subsystem-library", name: a[2], files }] : [],
    installed: a[2] === "control" ? { name: "control", version: "1.2.0", source: "index:paperboat-index", hub: null } : null }));
  else console.log(JSON.stringify({ name: a[2], version: "0.2.0", folder: ${JSON.stringify(path.join(out, "mytools"))}, files: files.length, hub: null }));
} else if (w === "package install") {   // its --json answer, pretty-printed: what it put in, which the toast says
  console.error("installing mytools 0.2.0");
  console.log(JSON.stringify({ name: "mytools", version: "0.2.0", installed: [{ kind: "subsystem-library", name: "mytools" }, { kind: "subsystem-library", name: "mytools-2" }], pending: [], skipped: [] }, null, 2));
}
else process.exit(1);
`,
    { mode: 0o755 },
  );
  const env = testEnv(tmp, { PAPERBOAT_BIN: cli });
  const app = await startApp(tmp, { folder, env });
  const { page } = app;
  try {
    const { cmd, run, until, mouse, still } = page;
    await cmd("Page.navigate", { url: app.url("loop.psf") });
    await until(
      "the flow to open",
      `(document.querySelector(".pg-flow .sum")?.textContent ?? "").startsWith("loop.psf")`,
      40000,
    );
    await run(`localStorage.setItem("simplicial.make.folder", ${JSON.stringify(out)})`); // the folder made into last time

    const row = (name: string) =>
      `[...document.querySelectorAll(".hub-fly .file-row")].find((r) => r.querySelector(".nm")?.textContent === ${JSON.stringify(name)})`;
    const press = async (expr: string, init: { button?: string; modifiers?: number } = {}) => {
      const at = await still(expr);
      assert.ok(at, `nothing at ${expr}`);
      for (const type of ["mousePressed", "mouseReleased"])
        await cmd("Input.dispatchMouseEvent", {
          type,
          x: at[0],
          y: at[1],
          button: init.button ?? "left",
          clickCount: 1,
          modifiers: init.modifiers ?? 0,
        });
    };
    await mouse(`document.querySelector(".ws-files")`);
    await until("the hub tree", `${row("lib")}`);
    await mouse(row("lib"));
    await until("lib's files", `${row("tank.pss")}`);
    // the key that adds a row to the choice: Cmd on macOS, where Chrome takes a Ctrl-click for a right click (#374)
    const add = shortcutModifier().mask; // Meta : Ctrl
    await press(row("level-controller.pss"), { modifiers: add });
    await press(row("tank.pss"), { modifiers: add });
    await until(
      "both chosen",
      `${row("level-controller.pss")}.classList.contains("on") && ${row("tank.pss")}.classList.contains("on")`,
    );
    assert.equal(
      await run<string>(
        `document.querySelector(".pg-flow .sum")?.textContent.startsWith("loop.psf") ? "flow" : "moved"`,
      ),
      "flow",
      "a Ctrl click opens nothing",
    );

    // the menu on one of them: Make a package from these…, 2 files
    await press(row("tank.pss"), { button: "right" });
    const item = `[...document.querySelectorAll(".file-menu .menu-item")].find((i) => i.textContent.includes("Make a package from these…"))`;
    await until("the menu item", item);
    assert.match(await run<string>(`${item}.textContent`), /2 files/);
    await mouse(item);

    // the kit's dialog: each file and what takes it, what it becomes, what it needs; Where is the folder made into last
    await until(
      "the dialog",
      `document.querySelector(".make-package")?.textContent.includes("Make a package from 2 files")`,
    );
    await until(
      "what takes each",
      `[...document.querySelectorAll(".make-package .make-files .choice-row")].filter((f) => f.textContent.includes("Subsystems")).length === 2`,
    );
    // a name you have a package of already: warned, from where it came; another name, no warning
    const name = `document.querySelector(".make-package .make-name input")`;
    await run(`${name}.focus()`);
    await cmd("Input.insertText", { text: "control" });
    await until(
      "the name taken",
      `document.querySelector(".make-package .make-taken")?.textContent.includes("A package named control is installed")`,
    );
    assert.match(
      await run<string>(`document.querySelector(".make-package .make-taken").textContent`),
      /from paperboat-index · yours would be a second control/,
    );
    await run(`${name}.select()`);
    await cmd("Input.insertText", { text: "mytools" });
    await until("no warning", `!document.querySelector(".make-package .make-taken")`);

    // Add files…: the folder's other files something takes (fit.jl), unticked; notes.txt nothing takes, so not listed
    await mouse(
      `[...document.querySelectorAll(".make-package button")].find((b) => b.textContent.includes("Add files…"))`,
    );
    const fit = `[...document.querySelectorAll(".make-package .make-files .choice-row")].find((f) => f.textContent.includes("src/fit.jl"))`;
    await until("fit.jl added", fit);
    assert.match(await run<string>(`${fit}.textContent`), /Julia package/);
    assert.equal(await run<boolean>(`${fit}.querySelector("input").checked`), false, "added unticked");
    assert.equal(
      await run<number>(`document.querySelectorAll(".make-package .make-files .choice-row").length`),
      3,
      "notes.txt isn't listed",
    );
    await until(
      "what it becomes",
      `document.querySelector(".make-package")?.textContent.includes("mytools/level-controller, mytools/tank")`,
    );
    const text = await run<string>(`document.querySelector(".make-package").textContent`);
    assert.match(text, /Subsystems · Simplicial/);
    assert.match(text, /control \^0\.3\.1/);
    assert.match(text, /from level-controller\.pss/);
    assert.match(text, /CC-BY-4\.0/);
    await mouse(
      `[...document.querySelectorAll(".make-package button")].find((b) => b.textContent.trim() === "Make package")`,
    );

    // made, installed for you: one toast; the CLI asked as it should be
    await until(
      "the toast",
      `[...document.querySelectorAll(".toast")].some((t) => t.textContent.includes("mytools 0.2.0 made") && t.textContent.includes("installed for you · 2 app packages"))`,
      20000,
    );
    assert.ok(await run<boolean>(`!document.querySelector(".make-package")`), "the dialog closed");
    const asked = fs
      .readFileSync(said, "utf8")
      .split("\n")
      .filter((l) => l.startsWith("package make mytools") || l.startsWith("package install"));
    const files = `${path.join(folder, "lib", "level-controller.pss")} ${path.join(folder, "lib", "tank.pss")}`;
    assert.ok(asked.includes(`package make mytools ${files} --to ${out} --license CC-BY-4.0 --json`), asked.join("\n"));
    assert.ok(asked.includes(`package install --from ${path.join(out, "mytools")} --json`), asked.join("\n"));
    assert.deepEqual(page.errors, []);
  } finally {
    await app.stop();
  }
});
