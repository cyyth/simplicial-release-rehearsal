// End to end (M5, #6): open a flow from a folder, edit it (a block, the run's length), save it, reopen it. The real engine
// (the scratchpad station and the page server, from engine/build) and the built page (web/dist) in a headless Chromium,
// driven over CDP. Skipped where one is missing: build the engine and the page, and have chromium on PATH, the Flatpak
// org.chromium.Chromium, or CHROME=<binary>. `npm run e2e` (SIMPLICIAL_BUILD=<engine build folder>, SIMPLICIAL_E2E_TMP=<folder>).
import assert from "node:assert/strict";
import { spawnSync } from "node:child_process";
import fs from "node:fs";
import path from "node:path";
import { test } from "node:test";
import { missing, ROOT, sleep, startApp, tempDir, testEnv, waitFor } from "./harness.ts";

/** The stand-in CLI's note (`echo "$*" > file`) is there and whole: the file exists a moment before its line is written (#509). */
const noted = (file: string) => fs.existsSync(file) && fs.readFileSync(file, "utf8").endsWith("\n");

test("open a flow, edit it, save it, reopen it; Manage runtimes…; Open example, its Copy", {
  skip: missing,
  timeout: 180_000,
}, async () => {
  const tmp = tempDir("file");
  const folder = path.join(tmp, "flows");
  fs.mkdirSync(folder);
  const file = path.join(folder, "loop.psf");
  fs.writeFileSync(
    file,
    `${JSON.stringify({ paperboat: 1, station: { name: "scratchpad" }, flow: { nodes: [], edges: [] } }, null, 2)}\n`,
  );
  // a stand-in CLI: it notes what Manage runtimes…, Open example and the example's Copy ask of it, lists one example,
  // and knows no hub (no Malachite)
  const cli = path.join(tmp, "paperboat"),
    launched = path.join(tmp, "launcher-args"),
    opened = path.join(tmp, "example-args");
  const copied = path.join(tmp, "copy-args"),
    mine = path.join(tmp, "my work");
  const example = {
    id: "simplicial/09-modular-synth-cpp",
    app: "simplicial",
    kind: "simplicial",
    name: "09 Modular Synth",
    description: "A synth",
    path: "/x/09",
  };
  fs.writeFileSync(
    cli,
    `#!/bin/sh\ncase "$1 $2" in\n  "launcher --page") echo "$*" > ${launched}; exit 0 ;;\n` +
      `  "example list") echo '${JSON.stringify([example])}'; exit 0 ;;\n` +
      `  "example open") echo "$*" > ${opened}; echo '${JSON.stringify({ ...example, session: "s1" })}'; exit 0 ;;\n` +
      `  "example copy") echo "$*" > ${copied}; echo '${JSON.stringify({ ...example, path: `${mine}/09-modular-synth-cpp`, session: "s2" })}'; exit 0 ;;\nesac\nexit 1\n`,
    { mode: 0o755 },
  );
  const env = testEnv(tmp, { PAPERBOAT_BIN: cli });
  const app = await startApp(tmp, { folder, env });
  const { page, station, web } = app;
  try {
    const { cmd, run, until, click, key } = page;
    const open = app.url("loop.psf");
    const flowHead = `document.querySelector(".pg-flow .sum")?.textContent ?? ""`;
    const length = `document.querySelector('input[aria-label="Run length, s"]')?.value`;

    // open: the flow on its station, empty
    await cmd("Page.navigate", { url: open });
    await until(
      "the flow to open",
      `(${flowHead}).startsWith("loop.psf") && (${flowHead}).includes("0 blocks")`,
      40000,
    );

    // Screenshot and annotate's Save (the kit's): screenshots/<name>.png, .webp or .scene.toml, and bytes of that kind;
    // nothing else beside the flows
    const shot = (p: string, body: Uint8Array<ArrayBuffer> | string) =>
      fetch(`http://127.0.0.1:${web}/__paperboat/hub/file?${new URLSearchParams({ folder, path: p })}`, {
        method: "POST",
        headers: { "X-Paperboat-Page": "1" },
        body,
      });
    const png = new Uint8Array([0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a, 0, 0, 0, 13]);
    assert.equal((await shot("screenshots/a-light.png", png)).status, 200);
    assert.deepEqual([...fs.readFileSync(path.join(folder, "screenshots", "a-light.png"))], [...png]);
    assert.equal((await shot("screenshots/a.scene.toml", "version = 1\n")).status, 200);
    for (const [p, body] of [
      ["screenshots/b.png", "<svg/>"],
      ["screenshots/b.webp", png],
      ["notes.txt", "x"],
      ["screenshots/sub/b.png", png],
      ["screenshots/b.svg", "<svg/>"],
    ] as const) {
      assert.equal((await shot(p, body)).status, 400, p);
    }
    assert.deepEqual(fs.readdirSync(path.join(folder, "screenshots")).sort(), ["a-light.png", "a.scene.toml"]);
    assert.ok(!fs.existsSync(path.join(folder, "notes.txt")));
    // never through a link (an image over the flow), never more than 32 MiB
    const flowBefore = fs.readFileSync(path.join(folder, "loop.psf"));
    fs.symlinkSync(path.join(folder, "loop.psf"), path.join(folder, "screenshots", "link.png"));
    assert.equal((await shot("screenshots/link.png", png)).status, 400);
    assert.deepEqual(fs.readFileSync(path.join(folder, "loop.psf")), flowBefore);
    fs.rmSync(path.join(folder, "screenshots", "link.png"));
    const big = new Uint8Array((32 << 20) + 1);
    big.set(png);
    assert.equal((await shot("screenshots/big.png", big)).status, 413);
    assert.ok(!fs.existsSync(path.join(folder, "screenshots", "big.png")));

    // edit, right away (#55: an edit while the opened flow settled wasn't marked): a block from the library, and the
    // run's length in Run settings…
    await click(".pg-flow .key", "Add block");
    await until("the block library", `document.querySelector(".tk-block")`);
    await click(".tk-block");
    await until("the block on the Flow", `(${flowHead}).includes("1 block")`);
    await until("the block to be unsaved", `document.querySelector(".pg-flow .dirty")`);
    await click(".menubar .menu-title", "Run");
    await click(".menu .menu-item", "Run settings");
    await until("Run settings", length);
    await run(`document.querySelector('input[aria-label="Run length, s"]').select()`);
    await cmd("Input.insertText", { text: "25" });
    await key("Tab", "Tab", 9);
    await key("Escape", "Escape", 27);
    await until("the flow to be changed", `document.querySelector(".pg-flow .dirty")`);

    // save: Ctrl S writes it back where it came from
    await key("s", "KeyS", 83, 2);
    await until("the save", `!document.querySelector(".pg-flow .dirty")`);
    const saved = JSON.parse(fs.readFileSync(file, "utf8"));
    assert.equal(saved.paperboat, 1);
    assert.equal(saved.station.name, "scratchpad");
    assert.equal(saved.flow.nodes.length, 1);
    assert.equal(saved.run?.duration, 25);

    // reopen: a fresh page on the same file has both
    await cmd("Page.navigate", { url: "about:blank" });
    await cmd("Page.navigate", { url: open });
    await until(
      "the flow to open again",
      `(${flowHead}).startsWith("loop.psf") && (${flowHead}).includes("1 block")`,
      40000,
    );
    await click(".menubar .menu-title", "Run");
    await click(".menu .menu-item", "Run settings");
    await until("Run settings", length);
    assert.equal(await run(length), "25");
    await key("Escape", "Escape", 27);

    // Run › Manage runtimes…: the server asks the CLI for the Launcher on its Runtimes page (paperboat#69)
    await click(".menubar .menu-title", "Run");
    await click(".menu .menu-item", "Manage runtimes");
    await waitFor("the CLI asked for the Launcher", () => noted(launched), 6000);
    assert.equal(fs.readFileSync(launched, "utf8").trim(), "launcher --page runtimes");

    // Ctrl K, "Open example": the CLI's example is there, and Enter asks the CLI to open it (paperboat#72)
    await key("k", "KeyK", 75, 2);
    await until("the command search", `document.querySelector(".search-field input")`);
    await cmd("Input.insertText", { text: "Open example" });
    await until(
      "the example in Ctrl K",
      `[...document.querySelectorAll(".search-row")].some((r) => r.textContent.includes("Open example: 09 Modular Synth"))`,
    );
    await key("Enter", "Enter", 13);
    await waitFor("the CLI asked to open the example", () => noted(opened), 6000);
    // in place, its Copy going to the page's folder (paperboat#75)
    assert.equal(
      fs.readFileSync(opened, "utf8").trim(),
      `example open simplicial/09-modular-synth-cpp --to ${fs.realpathSync(folder)} --json`,
    );

    // the example's window (the URL `example open` gives it): the banner, and its Copy asks the CLI for a copy, opened
    await cmd("Page.navigate", { url: "about:blank" });
    await cmd("Page.navigate", {
      url: `http://127.0.0.1:${web}/?station=ws://localhost:${station}&example=simplicial/09-modular-synth-cpp&name=09%20Modular%20Synth&to=${encodeURIComponent(mine)}`,
    });
    await until(
      "the example banner",
      `document.querySelector(".example-banner")?.textContent.startsWith("09 Modular Synth This example is read-only.")`,
      40000,
    );
    await click(".example-banner .key", "Copy to "); // the folder, as ~/… when it is in the home folder
    await waitFor("the CLI asked to copy the example", () => noted(copied), 6000);
    assert.equal(
      fs.readFileSync(copied, "utf8").trim(),
      `example copy simplicial/09-modular-synth-cpp --to ${mine} --open --json`,
    );
    await until("the done toast", `/Copied to \\S*my work\\/09-modular-synth-cpp/.test(document.body.innerText)`);
    assert.deepEqual(page.errors, []);
  } finally {
    await app.stop();
  }
});

/** Every file under `dir` and what it holds: the same before and after a run means it wrote nothing there. */
const snapshot = (dir: string): Record<string, string> =>
  Object.fromEntries(
    (fs.readdirSync(dir, { recursive: true, withFileTypes: true }) as fs.Dirent[]).map((e) => {
      const p = path.join(e.parentPath, e.name);
      return [
        path.relative(dir, p) + (e.isDirectory() ? "/" : ""),
        e.isDirectory() ? "" : fs.readFileSync(p, "base64"),
      ];
    }),
  );

test("an example opened where it is is read-only: no save, no edit, a run writes nothing there, no Recent, no example hub", {
  skip: missing,
  timeout: 180_000,
}, async () => {
  const tmp = tempDir("ro");
  const home = path.join(tmp, "home"),
    mine = path.join(tmp, "mine");
  // a paperboat-examples checkout, as `paperboat example open` opens one: golden.py at its top, <group>/<example>/example.toml
  const repo = path.join(tmp, "paperboat-examples"),
    folder = path.join(repo, "simplicial", "00-loop"),
    hub = path.join(repo, "hubs", "lab");
  fs.mkdirSync(folder, { recursive: true });
  fs.mkdirSync(hub, { recursive: true });
  fs.mkdirSync(mine);
  fs.writeFileSync(path.join(repo, "golden.py"), "# the golden harness\n");
  fs.writeFileSync(path.join(folder, "example.toml"), 'kind = "simplicial"\napp = "simplicial"\nname = "00 Loop"\n');
  fs.writeFileSync(path.join(hub, "example.toml"), 'kind = "hub"\napp = "malachite"\nname = "Lab"\n');
  fs.writeFileSync(
    path.join(folder, "loop.psf"),
    `${JSON.stringify(
      {
        paperboat: 1,
        station: { name: "scratchpad" },
        flow: { nodes: [{ id: "c1", type: "constant", params: {}, pos: [0, 0] }], edges: [] },
        run: { duration: 0.5 },
      },
      null,
      2,
    )}\n`,
  );
  // no auto-maintenance: git's background gc would write and remove .git/objects/maintenance.lock under the snapshot
  const git = (...a: string[]) =>
    spawnSync("git", ["-C", repo, "-c", "maintenance.auto=false", "-c", "gc.auto=0", ...a], { encoding: "utf8" });
  const tracked =
    git("init", "-q").status === 0 &&
    git("add", "-A").status === 0 &&
    git("-c", "user.name=e2e", "-c", "user.email=e2e@localhost", "commit", "-qm", "examples").status === 0;
  const before = snapshot(repo);
  // a stand-in CLI that knows two hubs: the example's (as Malachite once listed the ones it opened) and the user's
  const cli = path.join(tmp, "paperboat");
  const hubList = [
    { id: "h_lab", name: "Lab", path: hub, place: "local", shown: hub },
    { id: "h_mine", name: "mine", path: mine, place: "local", shown: mine },
  ];
  fs.writeFileSync(
    cli,
    `#!/bin/sh\ncase "$1 $2" in\n  "hub list") echo '${JSON.stringify(hubList)}'; exit 0 ;;\n  "example list") echo '[]'; exit 0 ;;\nesac\nexit 1\n`,
    { mode: 0o755 },
  );
  const env: NodeJS.ProcessEnv = { ...process.env, PAPERBOAT_HOME: home, PAPERBOAT_ROOT: ROOT, PAPERBOAT_BIN: cli };
  delete env.PAPERBOAT_EXAMPLES_DIR; // the checkout is found by its markers, as the CLI's sibling one
  const app = await startApp(tmp, { folder, env });
  const { page, station, web } = app;
  try {
    const { cmd, run, until, click, key } = page;
    const flowHead = `document.querySelector(".pg-flow .sum")?.textContent ?? ""`;
    const base = `http://127.0.0.1:${web}`;

    // the server: the workspace is an example; a write into it is refused; Recent and the hubs leave it out
    // (a paperboat before 0.2.0-beta.9: no `root` in its list, so the checkout is known by its markers, without an id)
    const served = (await (await fetch(`${base}/__paperboat/workspace`)).json()) as {
      workspace: { example?: { id: string; name: string } };
    };
    assert.deepEqual(served.workspace.example, { id: "", name: "00-loop" });
    const write = (p: string) =>
      fetch(`${base}/__paperboat/hub/file?${new URLSearchParams({ folder, path: p })}`, {
        method: "POST",
        headers: { "X-Paperboat-Page": "1" },
        body: "{}",
      });
    for (const p of ["loop.psf", "new.psf", "flows/new.psf", "screenshots/a.scene.toml"]) {
      const r = await write(p);
      assert.equal(r.status, 403, p);
      assert.match(await r.text(), /is in an example, which is read-only: copy the example to change it/);
    }
    assert.equal(
      (await fetch(`${base}/__paperboat/hub/file?${new URLSearchParams({ folder, path: "loop.psf" })}`)).status,
      200,
    ); // reading is fine
    assert.deepEqual(
      ((await (await fetch(`${base}/__paperboat/hubs`)).json()) as { id: string }[]).map((h) => h.id),
      ["h_mine"],
    );
    const switched = await fetch(`${base}/__paperboat/workspace`, {
      method: "POST",
      headers: { "X-Paperboat-Page": "1" },
      body: JSON.stringify({ hub: "h_lab" }),
    });
    assert.equal(switched.status, 404); // the example's hub is no hub to work in

    // the page, as `paperboat example open` opens it: the banner, the flow on its station, nothing to edit or save
    await cmd("Page.navigate", {
      url: `${base}/?station=ws://localhost:${station}&open=:loop.psf&example=simplicial/00-loop&name=00%20Loop&to=${encodeURIComponent(mine)}`,
    });
    await until(
      "the example's flow",
      `(${flowHead}).startsWith("loop.psf") && (${flowHead}).includes("1 block")`,
      40000,
    );
    await until(
      "the example banner",
      `document.querySelector(".example-banner")?.textContent.startsWith("00 Loop This example is read-only.")`,
    );
    await sleep(1500); // the opened flow settles (projectSession.ts)
    assert.equal(
      await run<boolean>(
        `[...document.querySelectorAll(".pg-flow .key")].find((k) => k.textContent.includes("Add block"))?.disabled`,
      ),
      true,
    );
    assert.equal(
      await run<boolean>(
        `[...document.querySelectorAll("button")].find((k) => k.textContent.trim() === "Variable")?.disabled`,
      ),
      true,
    );
    await click(".menubar .menu-title", "File");
    const item = (label: string) =>
      `[...document.querySelectorAll(".menu .menu-item")].find((m) => m.textContent.trim().startsWith(${JSON.stringify(label)}))`;
    await until("the File menu", item("Save as"));
    for (const label of ["Save", "Save as"]) {
      assert.equal(
        await run<boolean>(
          `(() => { const m = ${item(label)}; return m.disabled || m.getAttribute("aria-disabled") === "true"; })()`,
        ),
        true,
        label,
      );
    }
    assert.match(await run<string>(`${item("Save")}.title || ${item("Save")}.textContent`), /read-only|copy it/);
    await key("Escape", "Escape", 27);
    await key("s", "KeyS", 83, 2); // Ctrl S: nothing to save into an example
    await key("z", "KeyZ", 90, 2); // nor anything to undo

    // a run: it goes, and leaves the example as it was
    await key("r", "KeyR", 82, 2);
    await until(
      "the run to end",
      `document.querySelector(".run-status.status-done, .run-status.status-failed")`,
      40000,
    );
    assert.equal(await run<boolean>(`!!document.querySelector(".run-status.status-done")`), true);
    await sleep(500); // a write the run made would land in this time: none must
    assert.deepEqual(snapshot(repo), before);
    if (tracked) assert.equal(git("status", "--porcelain", "--ignored").stdout, "");
    // Recent has none of it: not the folder, not the flow
    const recent = fs.existsSync(path.join(home, "recent.json"))
      ? (JSON.parse(fs.readFileSync(path.join(home, "recent.json"), "utf8")).recent as { path: string }[])
      : [];
    assert.deepEqual(
      recent.filter((e) => e.path.includes("paperboat-examples")),
      [],
    );
    assert.deepEqual(page.errors, []);
  } finally {
    await app.stop();
  }
});

test("a window on a server `example open` started (PAPERBOAT_EXAMPLE) has the banner and Copy without ?example=", {
  skip: missing,
  timeout: 180_000,
}, async () => {
  const tmp = tempDir("flag");
  const home = path.join(tmp, "home"),
    mine = path.join(tmp, "mine");
  // examples wherever the platform keeps them (no markers to guess from): its list's `root` says so (paperboat#85)
  const root = path.join(tmp, "examples"),
    folder = path.join(root, "simplicial", "00-loop");
  fs.mkdirSync(folder, { recursive: true });
  fs.mkdirSync(mine);
  fs.writeFileSync(
    path.join(folder, "loop.psf"),
    `${JSON.stringify(
      {
        paperboat: 1,
        station: { name: "scratchpad" },
        flow: { nodes: [{ id: "c1", type: "constant", params: {}, pos: [0, 0] }], edges: [] },
        run: { duration: 0.5 },
      },
      null,
      2,
    )}\n`,
  );
  const before = snapshot(root);
  const example = {
    id: "simplicial/00-loop",
    app: "simplicial",
    kind: "simplicial",
    name: "00 Loop",
    path: folder,
    root,
  };
  const cli = path.join(tmp, "paperboat"),
    copied = path.join(tmp, "copy-args");
  fs.writeFileSync(
    cli,
    `#!/bin/sh\ncase "$1 $2" in\n  "hub list") echo '[]'; exit 0 ;;\n` +
      `  "example list") echo '${JSON.stringify([example])}'; exit 0 ;;\n` +
      `  "example copy") echo "$*" > ${copied}; echo '${JSON.stringify({ ...example, path: path.join(mine, "00-loop"), session: "s2" })}'; exit 0 ;;\nesac\nexit 1\n`,
    { mode: 0o755 },
  );
  const env: NodeJS.ProcessEnv = {
    ...process.env,
    PAPERBOAT_HOME: home,
    PAPERBOAT_ROOT: ROOT,
    PAPERBOAT_BIN: cli,
    PAPERBOAT_EXAMPLE: example.id,
  };
  delete env.PAPERBOAT_EXAMPLES_DIR;
  const app = await startApp(tmp, { folder, env });
  const { page, station, web } = app;
  try {
    const { cmd, run, until, click } = page;
    const base = `http://127.0.0.1:${web}`;

    // the server: its folder is the example it was started as; a write there is refused
    const served = (await (await fetch(`${base}/__paperboat/workspace`)).json()) as {
      workspace: { example?: { id: string; name: string } };
    };
    assert.deepEqual(served.workspace.example, { id: "simplicial/00-loop", name: "00 Loop" });
    const w = await fetch(`${base}/__paperboat/hub/file?${new URLSearchParams({ folder, path: "loop.psf" })}`, {
      method: "POST",
      headers: { "X-Paperboat-Page": "1" },
      body: "{}",
    });
    assert.equal(w.status, 403);

    // the page, at an address without ?example= (reloaded, or typed): the banner and a Copy that asks where
    await cmd("Page.navigate", { url: `${base}/?station=ws://localhost:${station}&open=:loop.psf` });
    await until(
      "the example banner",
      `document.querySelector(".example-banner")?.textContent.startsWith("00 Loop This example is read-only.")`,
      40000,
    );
    assert.equal(
      await run<boolean>(
        `[...document.querySelectorAll("button")].find((k) => k.textContent.trim() === "Variable")?.disabled`,
      ),
      true,
    );
    await click(".example-banner .key", "Copy to a folder");
    await until(
      "where to copy it",
      `[...document.querySelectorAll(".dialog, [role=dialog]")].some((d) => d.textContent.includes("Copy the example to"))`,
    );
    await run(`document.querySelector(".ws-path input").focus()`);
    await cmd("Input.insertText", { text: mine });
    await click(".ws-ask .key", "Open");
    await waitFor("the CLI asked to copy the example", () => noted(copied), 8000);
    assert.equal(fs.readFileSync(copied, "utf8").trim(), `example copy simplicial/00-loop --to ${mine} --open --json`);
    await until("the copy's note", `document.body.innerText.includes("Copied to")`);
    assert.deepEqual(snapshot(root), before);
    assert.deepEqual(page.errors, []);
  } finally {
    await app.stop();
  }
});
