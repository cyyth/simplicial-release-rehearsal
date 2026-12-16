// The questions before a flow opens on a station that isn't this window's (src/flowNotices.ts).
import assert from "node:assert/strict";
import { test } from "node:test";
import {
  cantFindNotice,
  notThisNotice,
  openStationNotice,
  otherScratchpadNotice,
  otherStationNotice,
  startedOtherNotice,
} from "../src/flowNotices.ts";

const labels = (n: { actions: { label: string; primary?: boolean }[] }) =>
  n.actions.map((a) => (a.primary ? `*${a.label}` : a.label));
const none = () => {};

test("E1: Find the station… only in a hub; Open without a station; Cancel last", () => {
  const made = { name: "cart", version: "0.2.0", path: "../cart.pst" };
  const inHub = cantFindNotice(made, "f.psf", [["../cart.pst", "not there"]], { find: none, without: none });
  assert.equal(inHub.title, "Can't find cart 0.2.0");
  assert.match(inHub.text[0], /^f\.psf is a flow on cart, and points to \.\.\/cart\.pst, which isn't there\. /);
  assert.deepEqual(labels(inHub), ["*Find the station…", "Open without a station", "Cancel"]);
  const outside = cantFindNotice({ name: "cart" }, "f.psf", undefined, { without: none });
  assert.deepEqual(labels(outside), ["Open without a station", "Cancel"]);
  assert.match(outside.text[0], /^f\.psf is a flow on cart\. No station called cart/);
});

test("another Simplicial's scratchpad on the port: it says so and what to do", () => {
  const n = otherScratchpadNotice("f.psf", 51301, none);
  assert.equal(n.title, "Another scratchpad is using port 51301");
  assert.match(n.text[0], /^f\.psf needs .* Stop the other one, then restart Simplicial\.$/);
  assert.deepEqual(labels(n), ["Open without a station", "Cancel"]);
});

test("E5 and a .pst: Switch, New window, Cancel", () => {
  const e5 = otherStationNotice("f", "pendulum", "cart", { switch: none, newWindow: none });
  assert.equal(e5.title, "Open f on cart?");
  assert.match(e5.text[0], /^This window works on pendulum\. Switch it to cart, or open f in a new window/);
  assert.deepEqual(labels(e5), ["*Switch", "New window", "Cancel"]);
  assert.equal(
    openStationNotice(undefined, "x.pst", "pendulum", { switch: none, newWindow: none }).title,
    "Open x.pst?",
  );
  assert.match(
    openStationNotice({ name: "cart" }, "x.pst", "pendulum", { switch: none, newWindow: none }).text[0],
    /Switch it to cart \(a new flow on its starter\)/,
  );
});

test("#263 and Find the station…'s other station: open it here, or Cancel", () => {
  assert.deepEqual(labels(startedOtherNotice("f", "cart", "cart-engine", none)), ["*Open on this station", "Cancel"]);
  const n = notThisNotice("f", { name: "cart", version: "0.3.0" }, { name: "pend" }, none);
  assert.equal(n.title, "This is cart, not pend");
  assert.match(n.text[0], /^Open f on cart 0\.3\.0\?/);
  assert.deepEqual(labels(n), ["*Use it", "Cancel"]);
});
