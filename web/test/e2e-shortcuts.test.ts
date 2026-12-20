import assert from "node:assert/strict";
import { test } from "node:test";
import { platformModifiers, shortcut, shortcutModifier } from "../e2e/shortcuts.ts";

test("browser shortcuts use Command on macOS and Control on other systems", () => {
  assert.deepEqual(shortcutModifier("darwin"), {
    key: "Meta",
    code: "MetaLeft",
    virtualKeyCode: 91,
    mask: 4,
  });
  assert.equal(shortcut("r", "darwin"), "Meta+r");
  assert.equal(platformModifiers(3, "darwin"), 5, "keep Alt while converting Control to Meta");

  assert.deepEqual(shortcutModifier("linux"), {
    key: "Control",
    code: "ControlLeft",
    virtualKeyCode: 17,
    mask: 2,
  });
  assert.equal(shortcut("r", "linux"), "Control+r");
  assert.equal(platformModifiers(3, "linux"), 3);
});
