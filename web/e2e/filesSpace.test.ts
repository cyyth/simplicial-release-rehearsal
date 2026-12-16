// End to end (julix#142; the kit's FileTree, paperboat-ui#403): in the Files tree the well's key opens over the bay, plain
// Space chooses the row with the focus and lets it go again, Enter opens it, and Space in a text field is still a space.
// The real engine and page in a headless Chromium, driven over CDP; a stand-in CLI. `npm run e2e` (SIMPLICIAL_BUILD=<engine
// build folder>).
import assert from "node:assert/strict";
import fs from "node:fs";
import path from "node:path";
import { test } from "node:test";
import { missing, sleep, startApp, tempDir, testEnv } from "./harness.ts";

test("Files: Space chooses the focused row, Enter opens it; Space in a field types a space", {
  skip: missing,
  timeout: 180_000,
}, async () => {
  const tmp = tempDir("space");
  const folder = path.join(tmp, "lab"),
    cli = path.join(tmp, "paperboat");
  fs.mkdirSync(folder, { recursive: true });
  // two flows that differ, so that one taken for the other shows
  for (const [name, nodes] of [
    ["loop", []],
    ["other", [{ id: "sine", type: "sine", params: {}, pos: [0, 0] }]],
  ] as const)
    fs.writeFileSync(
      path.join(folder, `${name}.psf`),
      `${JSON.stringify({ paperboat: 1, station: { name: "scratchpad" }, flow: { nodes, edges: [] } }, null, 2)}\n`,
    );
  fs.writeFileSync(
    cli,
    `#!/bin/sh
case "$1 $2" in
  "app list") echo '[{"name":"simplicial","label":"Simplicial","installed":{},"opens":["psf","pst"]}]' ;;
  "session list") echo '[]' ;;
  *) exit 1 ;;
esac
`,
    { mode: 0o755 },
  );
  const app = await startApp(tmp, { folder, env: testEnv(tmp, { PAPERBOAT_BIN: cli }) });
  try {
    const { cmd, run, until, key, mouse } = app.page;
    // every time the open flow is marked unsaved, however briefly: nothing here edits one
    await cmd("Page.addScriptToEvaluateOnNewDocument", {
      source: `window.marked = [];
        new MutationObserver(() => {
          if (document.querySelector(".pg-flow .dirty")) window.marked.push(document.querySelector(".pg-flow .sum").textContent);
        }).observe(document, { childList: true, subtree: true });`,
    });
    await cmd("Page.navigate", { url: app.url("loop.psf") });
    await until(
      "the flow to open",
      `(document.querySelector(".pg-flow .sum")?.textContent ?? "").startsWith("loop.psf")`,
      40000,
    );
    const row = (n: string) =>
      `[...document.querySelectorAll(".hub-fly .file-row")].find((r) => r.textContent.includes("${n}"))`;
    const selected = (n: string) => run<string>(`(${row(n)}).getAttribute("aria-selected")`);
    await mouse(`document.querySelector(".ws-files")`);
    await until("the rows", `${row("other.psf")}`);
    assert.equal(await selected("other.psf"), "false");

    await run(`(${row("other.psf")}).focus()`);
    await key(" ", "Space", 32);
    assert.equal(await selected("other.psf"), "true", "Space chooses the row with the focus");
    assert.equal(await selected("loop.psf"), "true", "beside the open file's row");
    assert.ok(
      await run<boolean>(`document.querySelector(".pg-flow .sum").textContent.startsWith("loop.psf")`),
      "it opens nothing",
    );
    await key(" ", "Space", 32);
    assert.equal(await selected("other.psf"), "false", "Space again lets it go");

    await key("Enter", "Enter", 13);
    await until(
      "the file Enter opened",
      `(document.querySelector(".pg-flow .sum")?.textContent ?? "").startsWith("other.psf")`,
    );
    // A file just opened has no changes (#605: for a moment it was compared with what was open before it, and an Enter in
    // that moment asked to save it). The moment is the page's own: 60 ms, then 250 ms (projectSession.ts).
    await sleep(600);
    assert.deepEqual(await run<string[]>("window.marked"), [], "a file opened is never marked unsaved");

    // in a text field, Space is a space: the Ctrl K search
    await key("k", "KeyK", 75, 2);
    await until("the search", `document.querySelector('input[role="combobox"]')`);
    await run(`document.querySelector('input[role="combobox"]').focus()`);
    for (const text of ["a", " ", "b"])
      await cmd("Input.dispatchKeyEvent", {
        type: "keyDown",
        key: text,
        code: text === " " ? "Space" : `Key${text.toUpperCase()}`,
        windowsVirtualKeyCode: text === " " ? 32 : text.toUpperCase().charCodeAt(0),
        text,
      });
    assert.equal(await run<string>(`document.querySelector('input[role="combobox"]').value`), "a b");
  } finally {
    await app.stop();
  }
});
