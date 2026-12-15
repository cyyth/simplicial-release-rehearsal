// Keys as a Mac shows them (paperboat-ui#241): the kit's describe() writes Ctrl as ⌘ there, so a key label
// Simplicial writes itself goes through it. What may still spell "Ctrl …" is the registry's form the kit shows through
// describe (a command's `shortcut`, a panel's `keys`), and the keys that stay Ctrl on a Mac.
import assert from "node:assert/strict";
import fs from "node:fs";
import path from "node:path";
import { test } from "node:test";

const root = path.join(import.meta.dirname, "../..");
const DIRS = ["web/src"];

const ALLOWED: [file: RegExp, line: RegExp, why: string][] = [
  [
    /./,
    /\bshortcut[:=]\s*"/,
    "a command's or a Key's shortcut: the kit's menus, search and Settings › Shortcuts describe it",
  ],
  [/./, /\bkeys[:=]\s*"/, "a panel's or the notch's keys: the kit describes them"],
  [
    /^web\/src\/menus\.ts$/,
    /^\s*(\.\.\.\(.*\? \[)?(edit|later|drawer)\(/,
    "a command's shortcut, given to the menus' own helpers",
  ],
  [
    /^web\/src\/windowLayout\.ts$/,
    /^\s*\w+: \["\w[^"]*", "Ctrl /,
    "PANE_NAME: a panel's keys, the kit's PanelsKey describes them",
  ],
  [
    /^web\/src\/flow\/FlowEditor\.tsx$/,
    /^\s*\["[^"]+", "[^"]*`Ctrl`/,
    "a canvas gesture: the kit's CanvasTools shows each key through describe",
  ],
  [/^web\/src\/docs\.ts$/, /\btitle: "/, "a help id's title: read by the docs export as written"],
  [/^web\/src\/messages\.ts$/, /\bfix: "/, "a message's fix, for the docs' Messages page"],
  [/^web\/src\/make\.ts$/, /MAKE_WHY = "/, "the registry's form: App.tsx shows it through describe"],
];

test("no key label Simplicial writes spells Ctrl itself: each goes through the kit's describe (⌘ on a Mac)", () => {
  const found: string[] = [];
  for (const dir of DIRS) {
    const files = fs
      .readdirSync(path.join(root, dir), { recursive: true, encoding: "utf8" })
      .filter((f) => /\.(ts|tsx|js|jsx)$/.test(f) && !f.endsWith(".d.ts"));
    for (const f of files) {
      const file = `${dir}/${f}`;
      fs.readFileSync(path.join(root, file), "utf8")
        .split("\n")
        .forEach((line, i) => {
          if (/^\s*(\/\/|\*|\/\*|\{\/\*)/.test(line)) return; // a comment
          const code = line.replace(/\s\/\/\s.*$/, "");
          if (!/\bCtrl[ +`]/.test(code) || /\bdescribe(Keys)?\(/.test(code)) return;
          if (ALLOWED.some(([f, l]) => f.test(file) && l.test(code))) return;
          found.push(`${file}:${i + 1}: ${line.trim()}`);
        });
    }
  }
  assert.deepEqual(found, []);
});
