// End to end: F1 in the page (paperboat-ui docs/export.md), as App has it (docs.ts f1Key). With the focus in a panel or
// a dialog it opens that one's page in the docs (help/<id>.html, at the release's own docs on its tag, else at "next");
// with nothing that has one, Simplicial's docs. A refusal of the engine's (its id in X-Paperboat-Msg) is a toast whose Learn more opens the
// engine's message's page. window.open is a stand-in that writes down where it was sent.
import assert from "node:assert/strict";
import fs from "node:fs";
import path from "node:path";
import { test } from "node:test";
import { docsVersion } from "@paperboatlab/ui/export/files";
import { missing, ROOT, sleep, startApp, tempDir, testEnv } from "./harness.ts";

// the docs the page opens are the build's (web/scripts/build.ts): this release's on the commit of its tag, else "next"
const DOCS = `https://paperboatlab.org/docs/simplicial/${docsVersion(ROOT)}/`;

test("F1: the docs' page of the focused panel or dialog, else the docs; Learn more on an engine's refusal", {
  skip: missing,
  timeout: 180_000,
}, async () => {
  const tmp = tempDir("f1");
  const folder = path.join(tmp, "flows"),
    home = path.join(tmp, "home");
  fs.mkdirSync(folder);
  fs.mkdirSync(home);
  // the flow it opens, empty (as file.test.ts has it)
  fs.writeFileSync(
    path.join(folder, "loop.psf"),
    `${JSON.stringify({ paperboat: 1, station: { name: "scratchpad" }, flow: { nodes: [], edges: [] } }, null, 2)}\n`,
  );
  const env = testEnv(tmp, { HOME: home });
  const app = await startApp(tmp, { folder, env });
  const { page } = app;
  try {
    const { cmd, run, until, settled, key } = page;
    // where the page sends a new window: written down, nothing opened
    await cmd("Page.addScriptToEvaluateOnNewDocument", {
      source: "window.open = (url) => { window.__opened = String(url); return null; };",
    });
    // a flow on its station (as file.test.ts opens one): its panels; then closed (Ctrl W), the Start page
    await cmd("Page.navigate", { url: app.url("loop.psf") });
    await until(
      "the flow on its station",
      `!document.querySelector(".pcol")?.hidden && (document.querySelector(".pg-flow .sum")?.textContent ?? "").startsWith("loop.psf")`,
      40000,
    );
    await settled();
    // and the opened flow taken as it settled (projectSession: its parts quiet for a moment), which the page doesn't show:
    // a close before then, with the CPU throttled below, can find it changed and ask about it
    await sleep(500);

    /** F1 with the focus on `focus` (an expression for an element, or null: nothing focused): where it sent the window. */
    const f1 = async (focus: string) => {
      const took = await run<boolean>(
        `(() => { window.__opened = ""; document.activeElement?.blur?.(); const e = ${focus}; e?.focus(); return !e || document.activeElement === e; })()`,
      );
      assert.ok(took, `the focus on ${focus}`);
      await key("F1", "F1", 112);
      await until("F1's window", "window.__opened");
      return run<string>("window.__opened");
    };
    // the first thing in it that takes the focus: not disabled, not in a page Navigator isn't showing (inert), not hidden
    const inside = (
      id: string,
    ) => `([...document.querySelectorAll('[data-help="${id}"] button, [data-help="${id}"] input, [data-help="${id}"] [tabindex]')]
      .find((e) => !e.disabled && !e.closest("[inert]") && e.getClientRects().length > 0) ?? null)`;

    // the Flow page (Alt 2): Navigator shows the Station page first and keeps the others inert
    await key("2", "Digit2", 50, 1);
    await until("the Flow page", `!document.querySelector(".pg-flow")?.inert`);
    for (const id of ["simplicial.panel.flow", "simplicial.panel.variables"]) {
      assert.ok(await run<boolean>(`!!${inside(id)}`), `${id} has something to focus`);
      assert.equal(await f1(inside(id)), `${DOCS}help/${id}.html`);
    }
    // closed under a CI runner's speed (simplicial#418): the starter the close loads behind Start settles slowly, and
    // a change after it settled once must not make Start's switch of folder ask about a flow nobody sees
    await cmd("Emulation.setCPUThrottlingRate", { rate: 6 });
    await key("w", "KeyW", 87, 2);
    await until("Start", inside("simplicial.page.start"));
    assert.equal(await f1("null"), DOCS, "nothing focused: the docs");
    assert.equal(await f1(inside("simplicial.page.start")), `${DOCS}help/simplicial.page.start.html`);
    // Settings (Ctrl ,): a kit dialog, its id from the HelpScope
    await key(",", "Comma", 188, 2);
    await until("Settings", `document.querySelector('[data-help="simplicial.dialog.settings"]')`);
    assert.equal(await f1(inside("simplicial.dialog.settings")), `${DOCS}help/simplicial.dialog.settings.html`);
    await key("Escape", "Escape", 27);
    await until("Settings closed", `!document.querySelector('[data-help="simplicial.dialog.settings"]')`);

    // Open folder… (Ctrl Shift O; a browser has no system dialog, so the path typed): F1 there, then a folder that
    // isn't, which the engine refuses with its message's id
    await key("O", "KeyO", 79, 2 | 8);
    await until("Open folder", `document.querySelector('[data-help="simplicial.dialog.open-folder"] input')`);
    assert.equal(await f1(inside("simplicial.dialog.open-folder")), `${DOCS}help/simplicial.dialog.open-folder.html`);
    // the path typed over what the dialog starts with (the workspace's own folder)
    await run(
      `(() => { const i = document.querySelector('[data-help="simplicial.dialog.open-folder"] input'); i.focus(); i.select(); })()`,
    );
    await cmd("Input.insertText", { text: path.join(tmp, "no such folder") });
    await key("Enter", "Enter", 13);
    // nothing is open on Start: no question about an untitled flow first (simplicial#418), the folder's refusal at once
    const asked = `[...document.querySelectorAll("button")].some((b) => b.textContent.trim() === "Don't save")`;
    await until(
      "the refusal's toast",
      `${asked} || [...document.querySelectorAll(".toast")].some((t) => t.textContent.includes("Can't change the workspace"))`,
      40000,
    );
    assert.equal(await run<boolean>(asked), false, "Start asks nothing about a flow it doesn't show");
    await cmd("Emulation.setCPUThrottlingRate", { rate: 1 });
    await until(
      "the refusal's toast",
      `[...document.querySelectorAll(".toast")].some((t) => t.textContent.includes("Can't change the workspace"))`,
    ).catch(async (e: Error) => {
      // what there is instead: the toasts, a dialog, the Start page's opening
      const seen =
        await run<string>(`JSON.stringify({ toasts: [...document.querySelectorAll(".toast")].map((t) => t.textContent),
          dialogs: [...document.querySelectorAll("[role=dialog], dialog")].map((d) => d.textContent?.slice(0, 200)),
          opening: [...document.querySelectorAll(".ws-opening, [role=status]")].map((d) => d.textContent?.slice(0, 200)) })`);
      throw new Error(`${e.message}\n${seen}`);
    });
    const toast = await run<{
      text: string;
      more: string;
    }>(`(() => { const t = [...document.querySelectorAll(".toast")].find((t) => t.textContent.includes("Can't change the workspace"));
      return { text: t.textContent, more: t.querySelector("a.toast-more")?.getAttribute("href") ?? "" }; })()`);
    assert.match(toast.text, /no such folder/, "the engine's words");
    assert.equal(toast.more, `${DOCS}help/simplicial.msg.no-folder.html`, "Learn more: the engine's message");
    assert.deepEqual(page.errors, []);
  } finally {
    await app.stop();
  }
});
