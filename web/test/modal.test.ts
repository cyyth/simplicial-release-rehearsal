// A modal dialog keeps Tab inside it and the browser's reload off (simplicial#554, S4 and S5).
import assert from "node:assert/strict";
import { test } from "node:test";
import { isReload, tabTarget } from "../src/modal.ts";

test("Tab goes round inside the dialog: the last to the first, the first back to the last", () => {
  const keys = ["name", "every", "save", "cancel"];
  assert.equal(tabTarget(keys, "cancel", false), "name");
  assert.equal(tabTarget(keys, "name", true), "cancel");
  // inside, the browser's own step stays inside
  assert.equal(tabTarget(keys, "every", false), undefined);
  assert.equal(tabTarget(keys, "save", true), undefined);
});

test("focus that is not in the dialog (the page behind, nothing) comes in at the end Tab goes to", () => {
  const keys = ["name", "every", "save", "cancel"];
  assert.equal(tabTarget(keys, "page", false), "name");
  assert.equal(tabTarget(keys, null, false), "name");
  assert.equal(tabTarget(keys, "page", true), "cancel");
});

test("a dialog with nothing to reach leaves Tab alone", () => {
  assert.equal(tabTarget([], null, false), undefined);
});

test("reload: Ctrl R, Cmd R and F5, never Ctrl Alt R", () => {
  const key = (k: string, mods: object = {}) => ({ key: k, ctrlKey: false, metaKey: false, altKey: false, ...mods });
  assert.equal(isReload(key("r", { ctrlKey: true })), true);
  assert.equal(isReload(key("R", { metaKey: true })), true);
  assert.equal(isReload(key("F5")), true);
  assert.equal(isReload(key("r", { ctrlKey: true, altKey: true })), false);
  assert.equal(isReload(key("r")), false);
});
