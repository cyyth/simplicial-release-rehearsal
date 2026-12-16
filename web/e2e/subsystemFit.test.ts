// End to end: a flow with a subsystem opens with its view round all of it, every time. The subsystem's card measures
// itself before the other blocks are measured, and a fit asked for by then showed the card alone in half of the opens.
import assert from "node:assert/strict";
import fs from "node:fs";
import path from "node:path";
import { test } from "node:test";
import { missing, sleep, startApp, tempDir, testEnv } from "./harness.ts";

const OPENS = 12; // a fit too soon shows in about one open of two

test("a flow with a subsystem opens fitted to all of it", { skip: missing, timeout: 180_000 }, async () => {
  const tmp = tempDir("subsystem-fit");
  const folder = path.join(tmp, "flows");
  fs.mkdirSync(folder);
  fs.writeFileSync(
    path.join(folder, "sub.psf"),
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
    }),
  );
  const app = await startApp(tmp, { folder, env: testEnv(tmp) });
  const { page } = app;
  try {
    const { cmd, run, until, settled } = page;
    const node = (id: string) => `document.querySelector('.pg-flow .react-flow__node[data-id="${id}"]')`;
    // both inside the canvas, and as far from its left edge as from its right
    const fitted = `(() => {
      const c = document.querySelector(".pg-flow .react-flow").getBoundingClientRect();
      const [a, b] = [${node("sine")}, ${node("sub")}].map((n) => n.getBoundingClientRect());
      return a.left >= c.left && b.right <= c.right && Math.abs(a.left - c.left - (c.right - b.right)) < 4;
    })()`;
    for (let open = 1; open <= OPENS; open++) {
      await cmd("Page.navigate", { url: "about:blank" });
      await cmd("Page.navigate", { url: app.url("sub.psf") });
      await until("the flow", `document.querySelector(".pg-flow .sum")?.textContent.startsWith("sub.psf")`, 40000);
      await until("the blocks' nodes", `${node("sine")} && ${node("sub")}`);
      await until(`the view round both, open ${open}`, fitted, 5000);
      await settled();
      await sleep(200); // and it stays
      assert.equal(await run(fitted), true, `the view round both, open ${open}`);
    }
  } finally {
    await app.stop();
  }
});
