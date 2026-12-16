// End to end (#573): a flow of many blocks and wires opens in a few passes of the wire routing, not a pass for each render
// and for each block's measure (200 blocks took four minutes, the page frozen). The canvas says how many routes it has
// worked out (data-wire-passes); the test counts them, never the time, so it holds on a busy runner.
import assert from "node:assert/strict";
import fs from "node:fs";
import path from "node:path";
import { test } from "node:test";
import { missing, sleep, startApp, tempDir, testEnv } from "./harness.ts";

/** `count` Sum blocks in a grid, each fed by the one before it and by the one ten before it: wires that cross blocks. */
function crossed(count: number) {
  const nodes: object[] = [{ id: "sine", type: "sine", params: { frequency: 0.5 }, pos: [0, 0] }];
  const edges: object[] = [];
  const id = (i: number) => (i < 0 ? "sine" : `s${i}`);
  for (let i = 0; i < count; i++) {
    nodes.push({
      id: id(i),
      type: "sum",
      params: { signs: "++" },
      pos: [220 * ((i + 1) % 20), 160 * Math.floor((i + 1) / 20)],
    });
    edges.push({ from: [id(i - 1), "y"], to: [id(i), "a"] });
    edges.push({ from: [i < 10 ? "sine" : id(i - 10), "y"], to: [id(i), "b"] });
  }
  nodes.push({ id: "scope", type: "scope", pos: [0, 160 * Math.ceil(count / 20) + 160] });
  edges.push({ from: [id(count - 1), "y"], to: ["scope", "a"] });
  return { nodes, edges };
}

test("a flow of 60 blocks and 120 wires opens in a few passes of the wire routing", {
  skip: missing,
  timeout: 240_000,
}, async () => {
  const tmp = tempDir("bigflow");
  const folder = path.join(tmp, "flows");
  fs.mkdirSync(folder);
  fs.writeFileSync(
    path.join(folder, "big.psf"),
    JSON.stringify({ paperboat: 1, station: { name: "scratchpad" }, flow: crossed(60) }),
  );
  const app = await startApp(tmp, { folder, env: testEnv(tmp) });
  const { page } = app;
  try {
    await page.cmd("Page.navigate", { url: app.url("big.psf") });
    await page.until("the flow", `document.querySelector(".pg-flow .sum")?.textContent.startsWith("big.psf")`, 200_000);
    await page.until("its blocks", `document.querySelectorAll(".react-flow__node").length >= 61`, 60_000);
    const passes = () => page.run<number>(`Number(document.querySelector(".flow-canvas")?.dataset.wirePasses)`);
    // still: no pass for a while
    let last = await passes();
    for (let still = 0; still < 6; ) {
      await sleep(500);
      const now = await passes();
      still = now === last ? still + 1 : 0;
      last = now;
    }
    assert.ok(last >= 1, "the wires were routed");
    assert.ok(last <= 8, `the wires were routed ${last} times to open a flow of 60 blocks`);
    assert.deepEqual(page.errors, []);
  } finally {
    await app.stop();
  }
});
