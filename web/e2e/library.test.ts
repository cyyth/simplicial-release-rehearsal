// End to end: the block library (the Flow's Add block) on the kit's toolkit list and block cards. Its toolkits on their
// shelves; a search and Enter add the chosen card; a toolkit's row takes its own Enter (picks it, adds nothing); a card
// dragged onto the canvas lands there and closes the library; a toolkit not installed says how to install it.
import assert from "node:assert/strict";
import fs from "node:fs";
import path from "node:path";
import { test } from "node:test";
import { listingPaperboat, missing, startApp, tempDir, testEnv } from "./harness.ts";

test("the block library: toolkits on their shelves, search and Enter, a row's Enter, drag onto the canvas", {
  skip: missing,
  timeout: 180_000,
}, async () => {
  const tmp = tempDir("lib");
  const folder = path.join(tmp, "flows");
  fs.mkdirSync(folder);
  fs.writeFileSync(
    path.join(folder, "lib.psf"),
    `${JSON.stringify({ paperboat: 1, station: { name: "scratchpad" }, flow: { nodes: [], edges: [] } }, null, 2)}\n`,
  );
  const env = testEnv(tmp, { PAPERBOAT_BIN: listingPaperboat(tmp, ["meshop"]) });
  const app = await startApp(tmp, { folder, env });
  const { page } = app;
  try {
    const { cmd, run, until, click, key } = page;
    const flowHead = `document.querySelector(".pg-flow .sum")?.textContent ?? ""`;
    const library = `document.querySelector(".block-library")`;
    const sections = `[...document.querySelectorAll(".lib-cards .tk-section-head .group-label")].map((h) => h.textContent)`;
    const row = (name: string) => `document.querySelector('.lib-nav .tk-row[data-toolkit="${name}"]')`;
    await cmd("Page.navigate", { url: app.url("lib.psf") });
    await until("the flow to open", `(${flowHead}).startsWith("lib.psf") && (${flowHead}).includes("0 blocks")`, 40000);

    // the toolkits, built in first, a section of cards each
    await click(".pg-flow .key", "Add block");
    await until("the block library", `document.querySelector(".tk-block")`);
    const shelves = await run<string[]>(
      `[...document.querySelectorAll(".lib-nav [role=group]")].map((g) => g.getAttribute("aria-label"))`,
    );
    assert.equal(shelves[0], "Built in");
    assert.ok(
      await run<boolean>(
        `!!document.querySelector('.lib-nav [role=group][aria-label="Built in"] .tk-row[data-toolkit="continuous"]')`,
      ),
      "a built-in package the station names is built in (#195)",
    );
    assert.ok((await run<string[]>(sections)).includes("math"), "every toolkit a section");
    assert.equal(
      await run<string>(`document.querySelector(".lib-nav .tk-row[aria-selected=true] b").textContent`),
      "All",
    );

    // a search, then Enter adds the chosen card: the best match, first
    await until("the search focused", `document.activeElement?.getAttribute("aria-label") === "Search blocks"`);
    await cmd("Input.insertText", { text: "sine" });
    await until("Sine first", `document.querySelector(".tk-block[aria-selected=true] b")?.textContent === "Sine"`);
    await key("Enter", "Enter", 13);
    await until("the block on the Flow", `(${flowHead}).includes("1 block") && !${library}`);

    // a toolkit's row takes its own Enter: it picks the toolkit and adds nothing
    await click(".pg-flow .key", "Add block");
    await until("the block library", row("signal"));
    await run(`${row("signal")}.focus()`);
    await key("Enter", "Enter", 13);
    await until("signal's cards alone", `JSON.stringify(${sections}) === '["signal"]'`);
    assert.equal(await run<boolean>(`${row("signal")}.getAttribute("aria-selected") === "true"`), true);
    assert.ok((await run<string>(flowHead)).includes("1 block"), "Enter on a row adds no block");

    // a card dragged onto the canvas lands there, and the library closes
    await run(`(() => {
      const card = document.querySelector(".tk-block"), canvas = document.querySelector(".flow-canvas");
      const r = canvas.getBoundingClientRect(), at = { clientX: r.left + r.width / 3, clientY: r.top + r.height / 3 };
      const dt = new DataTransfer();
      card.dispatchEvent(new DragEvent("dragstart", { bubbles: true, cancelable: true, dataTransfer: dt }));
      canvas.dispatchEvent(new DragEvent("dragover", { bubbles: true, cancelable: true, dataTransfer: dt, ...at }));
      canvas.dispatchEvent(new DragEvent("drop", { bubbles: true, cancelable: true, dataTransfer: dt, ...at }));
      card.dispatchEvent(new DragEvent("dragend", { bubbles: true, dataTransfer: dt }));
    })()`);
    await until("the dragged block on the Flow", `(${flowHead}).includes("2 blocks") && !${library}`);

    // a toolkit not installed (one paperboat lists, where it isn't installed): its head, how to install it
    await click(".pg-flow .key", "Add block");
    await until("the block library", `document.querySelector(".tk-block")`);
    const absent = await run<string | null>(
      `document.querySelector('.lib-nav [role=group][aria-label="Not installed"] .tk-row')?.dataset.toolkit ?? null`,
    );
    if (absent) {
      await run(`${row(absent)}.click()`);
      await until(
        "its head",
        `document.querySelector(".lib-absent .tk-name")?.textContent.startsWith(${JSON.stringify(absent)})`,
      );
      assert.match(
        await run<string>(`document.querySelector(".lib-absent").textContent`),
        new RegExp(`paperboat toolkit install ${absent}`),
      );
    }
    await key("Escape", "Escape", 27);
    await until("the library closed", `!${library}`);
    assert.deepEqual(page.errors, []);
  } finally {
    await app.stop();
  }
});
