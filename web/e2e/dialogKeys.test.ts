// End to end: while a dialog is open (Settings, Ctrl K, Switch app), no key acts on the flow or the run behind it, with the
// focus in the dialog or on nothing (paperboat-ui#442: Ctrl R ran the flow behind Ctrl K; Ctrl X cut behind Settings).
import assert from "node:assert/strict";
import fs from "node:fs";
import path from "node:path";
import { test } from "node:test";
import { missing, sleep, startApp, tempDir, testEnv } from "./harness.ts";

const ALT = 1,
  CTRL = 2;

test("no key acts on the flow or the run behind a dialog", { skip: missing, timeout: 180_000 }, async () => {
  const tmp = tempDir("dialog-keys");
  const folder = path.join(tmp, "flows");
  fs.mkdirSync(folder);
  fs.writeFileSync(
    path.join(folder, "keys.psf"),
    JSON.stringify({
      paperboat: 1,
      station: { name: "scratchpad" },
      flow: {
        nodes: [
          { id: "sine", type: "sine", pos: [0, 0] },
          { id: "inside", type: "sine", pos: [340, 40] },
        ],
        edges: [],
        groups: [{ id: "sub", kind: "subsystem", nodes: ["inside"], pos: [320, 0] }],
      },
      run: { duration: 1 },
    }),
  );
  const app = await startApp(tmp, { folder, env: testEnv(tmp) });
  const { page } = app;
  try {
    const { cmd, run, until, settled, key, mouse, click } = page;
    await cmd("Page.navigate", { url: app.url("keys.psf") });
    await until("the flow", `document.querySelector(".pg-flow .sum")?.textContent.startsWith("keys.psf")`, 40000);
    const node = (id: string) => `document.querySelector('.pg-flow .react-flow__node[data-id="${id}"]')`;
    await until("the blocks' nodes", `${node("sine")} && ${node("sub")}`);
    await settled();
    await click(`.pg-flow button[aria-label="Fit to view"]`);
    // on screen, and nothing over them (the start screen goes as the flow opens)
    const onTop = (id: string) =>
      `(() => { const n = ${node(id)}, b = n?.getBoundingClientRect(); return n?.contains(document.elementFromPoint(b.x + b.width / 2, b.y + b.height / 2)); })()`;
    await until("the blocks", `${onTop("sine")} && ${onTop("sub")}`);
    await settled();
    const sum = () => run<string>(`document.querySelector(".pg-flow .sum").textContent`);
    const status = () => run<string | undefined>(`document.querySelector(".run-state")?.dataset.status`);
    const dialogs = () => run<number>(`document.querySelectorAll('[role="dialog"][aria-modal="true"]').length`);

    await mouse(node("sine"));
    await until("the block chosen", `${node("sine")}.classList.contains("selected")`);
    await key("c", "KeyC", 67, CTRL); // something to paste
    const was = { sum: await sum(), status: await status() };

    const opens: [string, () => Promise<void>][] = [
      ["Settings", () => key(",", "Comma", 188, CTRL)],
      ["Ctrl K", () => key("k", "KeyK", 75, CTRL)],
      ["Switch app", () => key("a", "KeyA", 65, ALT)],
    ];
    for (const [name, open] of opens) {
      for (const focus of ["in it", "on nothing"]) {
        await open();
        await until(name, `document.querySelectorAll('[role="dialog"][aria-modal="true"]').length === 1`);
        if (focus === "on nothing") await run(`document.activeElement.blur()`);
        else await run(`document.querySelector('[role="dialog"][aria-modal="true"] :is(button, input)').focus()`);
        const at = `behind ${name}, the focus ${focus}`;
        await key("v", "KeyV", 86, CTRL);
        await sleep(150);
        assert.equal(await sum(), was.sum, `Ctrl V pastes nothing ${at}`);
        await key("x", "KeyX", 88, CTRL);
        await sleep(150);
        assert.equal(await sum(), was.sum, `Ctrl X cuts nothing ${at}`);
        await key("r", "KeyR", 82, CTRL);
        await sleep(300);
        assert.equal(await status(), was.status, `Ctrl R runs nothing ${at}`);
        if (focus === "on nothing") await key("/", "Slash", 191);
        await sleep(150);
        assert.equal(await dialogs(), 1, `/ opens nothing ${at}`);
        assert.equal(await run<number>(`document.querySelectorAll(".search").length`), name === "Settings" ? 0 : 1, at);
        await key("Escape", "Escape", 27);
        await until(`${name} closed`, `!document.querySelector('[role="dialog"]')`);
      }
    }

    // inside a subsystem: Alt ↑ goes up a level, not behind a dialog
    await mouse(node("sub"), 2);
    await until("the subsystem's level", `${node("inside")} && !${node("sine")}`);
    await settled();
    await key(",", "Comma", 188, CTRL);
    await until("Settings", `document.querySelector('[role="dialog"]')`);
    await run(`document.activeElement.blur()`);
    await key("ArrowUp", "ArrowUp", 38, ALT);
    await sleep(300);
    assert.ok(
      await run<boolean>(`!!${node("inside")} && !${node("sine")}`),
      "Alt ↑ stays in the level behind Settings",
    );
    await key("Escape", "Escape", 27);
    await until("Settings closed", `!document.querySelector('[role="dialog"]')`);
    await key("ArrowUp", "ArrowUp", 38, ALT);
    await until("the level above", node("sine"));

    // and with nothing open they act again
    await mouse(node("sine"));
    await key("v", "KeyV", 86, CTRL);
    await until(
      "the pasted block",
      `document.querySelector(".pg-flow .sum").textContent !== ${JSON.stringify(was.sum)}`,
    );
    assert.deepEqual(page.errors, []);
  } finally {
    await app.stop();
  }
});
