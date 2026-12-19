// End to end: a selection on the Flow canvas, as the owner chose it (simplicial-selection-a4b7, option A). Ctrl-drag
// on the canvas draws the marquee, thin and solid in the accent (--accent-select), rounded; once the drag ends it is
// gone and no box is drawn round what it picked (React Flow's stays, unseen and click-through); each picked block takes
// --select-outline, a thin line in the accent set off it. A wire picked is the accent at 2 px, its handles and its remove
// key edged in the accent. Light and dark; SIMPLICIAL_E2E_SHOTS=<folder> saves each.
import assert from "node:assert/strict";
import fs from "node:fs";
import path from "node:path";
import { test } from "node:test";
import { missing, shot, sleep, startApp, tempDir, testEnv } from "./harness.ts";
import { shortcutModifier } from "./shortcuts.ts";

const primary = shortcutModifier();
const CTRL = primary.mask;

/** The page's accent, ink and --accent-select as computed colours, --radius-sm, and what width Chromium draws 1.5 px at. */
const TOKENS = `(() => {
  const probe = document.createElement("i");
  document.querySelector(".flow-canvas").append(probe);
  const colour = (v) => ((probe.style.color = v), getComputedStyle(probe).color);
  probe.style.borderTop = "1.5px solid";
  probe.style.borderRadius = "var(--radius-sm)";
  const out = { accent: colour("var(--accent)"), ink: colour("var(--line-ink)"), soft: colour("var(--accent-select)"),
    line: getComputedStyle(probe).borderTopWidth, radius: getComputedStyle(probe).borderTopLeftRadius };
  probe.remove();
  return out;
})()`;
type Tokens = { accent: string; ink: string; soft: string; line: string; radius: string };

test("a selection: the marquee only while dragging, no box after, a thin accent outline each; a wire in the accent", {
  skip: missing,
  timeout: 180_000,
}, async () => {
  const tmp = tempDir("selection");
  const folder = path.join(tmp, "flows");
  fs.mkdirSync(folder);
  fs.writeFileSync(
    path.join(folder, "pick.psf"),
    JSON.stringify({
      paperboat: 1,
      station: { name: "scratchpad" },
      flow: {
        nodes: [
          { id: "sine", type: "sine", pos: [0, 0] },
          { id: "scope", type: "scope", pos: [320, 0] },
          { id: "cmp", type: "compare", pos: [0, 240] },
        ],
        edges: [{ from: ["sine", "y"], to: ["scope", "a"] }],
      },
      run: { duration: 1 },
    }),
  );
  const app = await startApp(tmp, { folder, env: testEnv(tmp) });
  const { page } = app;
  try {
    const { cmd, run, until, settled, still } = page;
    await cmd("Page.navigate", { url: app.url("pick.psf") });
    await until("the flow", `document.querySelector(".pg-flow .sum")?.textContent.startsWith("pick.psf")`, 40000);
    await until("the blocks", `document.querySelectorAll(".pg-flow .react-flow__node").length === 3`);
    await still(`document.querySelector(".pg-flow .react-flow__node")`); // the view's glide (fitView)
    await settled();

    const node = (id: string) => `document.querySelector('.pg-flow .react-flow__node[data-id="${id}"]')`;
    const box = (id: string) =>
      run<{ x: number; y: number; r: number; b: number }>(
        `(() => { const b = ${node(id)}.getBoundingClientRect(); return { x: b.x, y: b.y, r: b.right, b: b.bottom }; })()`,
      );
    /** The selected node's face (a plate, a card or a frame) as its outline is drawn. */
    const outline = (id: string) =>
      run<string>(`(() => {
        const n = ${node(id)}, f = n.querySelector(".plate, .block, .group-frame, .port-pill") ?? n.firstElementChild;
        const s = getComputedStyle(f);
        return s.outlineStyle + " " + s.outlineWidth + " " + s.outlineColor + " " + s.outlineOffset;
      })()`);
    const move = (x: number, y: number, buttons = 0, modifiers = 0) =>
      cmd("Input.dispatchMouseEvent", { type: "mouseMoved", x, y, buttons, modifiers });

    for (const scheme of ["light", "dark"]) {
      await cmd("Emulation.setEmulatedMedia", { features: [{ name: "prefers-color-scheme", value: scheme }] });
      await settled(); // the theme's cross-fade
      const t = await run<Tokens>(TOKENS);
      assert.notEqual(t.accent, t.ink, `${scheme}: the accent is not the ink`);

      // The platform shortcut modifier drags round sine and scope from the empty canvas (a click there first: nothing picked).
      const [a, b] = [await box("sine"), await box("scope")];
      const from = [a.x - 40, a.y - 40],
        to = [b.r + 30, Math.max(a.b, b.b) + 30];
      await move(from[0], from[1]);
      for (const type of ["mousePressed", "mouseReleased"])
        await cmd("Input.dispatchMouseEvent", { type, x: from[0], y: from[1], button: "left", clickCount: 1 });
      await until(`${scheme}: nothing picked`, `!document.querySelector(".pg-flow .selected")`);
      await cmd("Input.dispatchKeyEvent", {
        type: "rawKeyDown",
        key: primary.key,
        code: primary.code,
        windowsVirtualKeyCode: primary.virtualKeyCode,
        modifiers: CTRL,
      });
      await move(from[0], from[1], 0, CTRL);
      await cmd("Input.dispatchMouseEvent", {
        type: "mousePressed",
        x: from[0],
        y: from[1],
        button: "left",
        buttons: 1,
        clickCount: 1,
        modifiers: CTRL,
      });
      for (let i = 1; i <= 8; i++)
        await move(from[0] + ((to[0] - from[0]) * i) / 8, from[1] + ((to[1] - from[1]) * i) / 8, 1, CTRL);
      await sleep(100);
      const marquee = await run<{ border: string; radius: string } | null>(`(() => {
        const m = document.querySelector(".pg-flow .react-flow__selection");
        if (!m) return null;
        const s = getComputedStyle(m);
        return { border: s.borderTopWidth + " " + s.borderTopStyle + " " + s.borderTopColor, radius: s.borderTopLeftRadius };
      })()`);
      assert.deepEqual(
        marquee,
        { border: `1px solid ${t.soft}`, radius: t.radius },
        `${scheme}: the marquee while dragging`,
      );
      await shot(page, `selection-marquee-${scheme}`);
      await cmd("Input.dispatchMouseEvent", {
        type: "mouseReleased",
        x: to[0],
        y: to[1],
        button: "left",
        buttons: 0,
        clickCount: 1,
        modifiers: CTRL,
      });
      await cmd("Input.dispatchKeyEvent", {
        type: "keyUp",
        key: primary.key,
        code: primary.code,
        windowsVirtualKeyCode: primary.virtualKeyCode,
      });
      await until(
        `${scheme}: sine and scope picked`,
        `[...document.querySelectorAll(".pg-flow .react-flow__node.selected")].map((n) => n.dataset.id).sort().join() === "scope,sine"`,
      );
      await settled();
      assert.equal(await run(`!!document.querySelector(".pg-flow .react-flow__selection")`), false, "no marquee after");
      // React Flow's box round the selection: unseen and click-through, if it is there at all
      const rect = await run<string | null>(`(() => {
        const r = document.querySelector(".pg-flow .react-flow__nodesselection-rect");
        if (!r) return null;
        const s = getComputedStyle(r);
        return [s.borderTopWidth, s.backgroundColor, s.pointerEvents, s.outlineStyle].join(" ");
      })()`);
      if (rect !== null) assert.equal(rect, "0px rgba(0, 0, 0, 0) none none", `${scheme}: no box round the selection`);
      for (const id of ["sine", "scope"])
        assert.equal(
          await outline(id),
          `solid ${t.line} ${t.accent} 3px`,
          `${scheme}: ${id} outlined thin in the accent`,
        );
      assert.match(await outline("cmp"), /^none /, `${scheme}: the block not picked has no outline`);
      await shot(page, `selection-blocks-${scheme}`);

      // a wire picked: the accent at 2 px, its handles and its remove key edged in the accent
      const [wx, wy] = await run<[number, number]>(`(() => {
        const p = document.querySelector(".pg-flow .wire-hit"), m = p.getPointAtLength(p.getTotalLength() / 2);
        const at = new DOMPoint(m.x, m.y).matrixTransform(p.getScreenCTM());
        return [at.x, at.y];
      })()`); // the middle of the wire, on it
      await move(wx, wy);
      for (const type of ["mousePressed", "mouseReleased"])
        await cmd("Input.dispatchMouseEvent", { type, x: wx, y: wy, button: "left", clickCount: 1 });
      await until(`${scheme}: the wire picked`, `document.querySelector(".pg-flow .react-flow__edge.selected")`);
      await until(`${scheme}: its remove key`, `document.querySelector(".wire-remove .remove")`);
      await settled();
      const wire = await run<{ stroke: string; width: string; bends: string[]; remove: string }>(`(() => {
        const p = getComputedStyle(document.querySelector(".pg-flow .react-flow__edge.selected .react-flow__edge-path"));
        const edge = (e) => { const s = getComputedStyle(e); return s.borderTopWidth + " " + s.borderTopStyle + " " + s.borderTopColor; };
        return { stroke: p.stroke, width: p.strokeWidth, bends: [...document.querySelectorAll(".wire-bend")].map(edge),
          remove: edge(document.querySelector(".wire-remove .remove")) };
      })()`);
      const edged = `${t.line} solid ${t.accent}`;
      assert.equal(wire.stroke, t.accent, `${scheme}: the wire is the accent`);
      assert.equal(wire.width, "2px", `${scheme}: 2 px`);
      assert.ok(wire.bends.length > 0, `${scheme}: its handles show`);
      for (const b of wire.bends) assert.equal(b, edged, `${scheme}: a handle edged in the accent`);
      assert.equal(wire.remove, edged, `${scheme}: its remove key edged in the accent`);
      await shot(page, `selection-wire-${scheme}`);
    }
    assert.deepEqual(page.errors, []);
  } finally {
    await app.stop();
  }
});
