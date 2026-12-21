// What the page says when a flow opens on its station, and its address across a station switch (stationLink.ts).
import assert from "node:assert/strict";
import { test } from "node:test";
import {
  apartNote,
  fromSearch,
  lookedList,
  movedNote,
  openedChanged,
  refOf,
  sharedStation,
  sharedPackage,
  otherWay,
  startOf,
  stationSearch,
  startedNote,
  toSearch,
  versionNote,
} from "../src/stationLink.ts";
import type { Place } from "../src/hubs.ts";

const at = {
  where: "workspace" as const,
  path: "stations/cart-pole.pst",
  name: "cart-pole",
  version: "0.3.0",
  sha256: "b",
};
const misfit = { key: "variables.h_max", why: "cart-pole 0.3.0 has no variable h_max", part: {} };

test("E2: found elsewhere than its path says where, and that Save keeps it", () => {
  const n = movedNote("level-loop", { name: "cart-pole", path: "../cart-pole.pst" }, at);
  assert.equal(n?.title, "Opened level-loop on cart-pole");
  assert.match(
    n?.detail ?? "",
    /at stations\/cart-pole\.pst; the flow pointed to \.\.\/cart-pole\.pst\. Save keeps the new place/,
  );
  assert.deepEqual([n?.state, n?.act], ["done", "save"], "the note carries the Save key");
  assert.equal(movedNote("x", { name: "cart-pole", path: "a.pst" }, { ...at, where: "path" }), null);
  assert.equal(movedNote("x", { name: "cart-pole" }, at), null, "no path to have moved from");
});

test("E3 and E4: another version, a changed station, changes that don't fit", () => {
  assert.equal(
    versionNote("level-loop", { name: "cart-pole", version: "0.2.0" }, at, [])?.title,
    "cart-pole is 0.3.0; level-loop was made on 0.2.0",
  );
  assert.equal(
    versionNote("level-loop", { name: "cart-pole", version: "0.3.0", sha256: "a" }, at, [])?.title,
    "cart-pole 0.3.0 changed since level-loop was saved",
  );
  const v = versionNote("level-loop", { name: "cart-pole", version: "0.2.0" }, at, [misfit, misfit]);
  assert.deepEqual(
    [v?.detail, v?.state, v?.act],
    ["2 of its changes don't fit.", "warning", "review"],
    "a warning in ink, with Review",
  );
  assert.equal(
    versionNote("level-loop", { name: "cart-pole", version: "0.2.0" }, at, [])?.act,
    undefined,
    "nothing to review",
  );
  assert.equal(
    versionNote("x", { name: "cart-pole", version: "0.3.0" }, at, [misfit])?.title,
    "1 change in x doesn't fit cart-pole 0.3.0",
  );
  assert.equal(versionNote("x", { name: "cart-pole", version: "0.3.0", sha256: "b" }, at, []), null);
  assert.match(apartNote("level-loop", "tank-rig", "tank-lab", "pump-rig").detail ?? "", /tank-rig stays in tank-lab/);
});

test("E1 lists where it looked", () => {
  assert.deepEqual(
    lookedList(
      {
        missing: { name: "x" },
        looked: [
          { where: "path", at: "../x.pst" },
          { where: "workspace" },
          { where: "installed" },
          { where: "running" },
        ],
      },
      "tank-lab",
    ),
    [
      ["../x.pst", "the flow's path"],
      ["tank-lab", "the hub"],
      ["installed stations", "yours and the examples"],
      ["running stations", "on this computer"],
    ],
  );
});

test("what starts a found station", () => {
  assert.deepEqual(startOf(at, { hub: "h1" }), { hub: "h1", path: "stations/cart-pole.pst" });
  assert.deepEqual(startOf({ ...at, where: "installed", path: "/x" }), { name: "cart-pole", version: "0.3.0" });
  assert.equal(startOf({ ...at, port: 51302 }, { hub: "h1" }), null, "it runs: nothing to start");
});

test("?open= survives the switch, with what started the station", () => {
  const s = toSearch(
    {
      station: "ws://localhost:51303",
      open: { hub: "h1", path: "flows/a:b.psf" },
      start: { hub: "h1", path: "s.pst" },
    },
    "station=ws://old&theme=dark",
  );
  assert.deepEqual(fromSearch(s), {
    station: "ws://localhost:51303",
    open: { hub: "h1", path: "flows/a:b.psf" },
    start: { hub: "h1", path: "s.pst" },
  });
  assert.match(s, /theme=dark/);
  // an example's window keeps its banner across a station switch (paperboat#75)
  const ex = "example=simplicial%2F09-modular-synth-cpp&name=09+Modular+Synth&to=%2Fhome%2Fme%2Fwork&cache=1";
  assert.equal(
    new URLSearchParams(toSearch({ station: "ws://localhost:51303" }, ex)).toString(),
    `${ex}&station=ws%3A%2F%2Flocalhost%3A51303`,
  );
  assert.deepEqual(fromSearch(toSearch({ open: { path: "a.psf" }, nostation: true, use: true })), {
    open: { path: "a.psf" },
    use: true,
    nostation: true,
  });
  assert.deepEqual(fromSearch("start=nope"), {});
  assert.deepEqual(fromSearch("open=flows%2Fa.psf"), { open: { path: "flows/a.psf" } }); // another app's bare path
});

test("an explicit station switch drops stale flow and start intent", () => {
  const search = stationSearch(
    "/h/current/simplicial/ws/station/51302",
    "open=h:old.psf&start=%7B%7D&use=1&nostation=1&theme=dark",
  );
  assert.deepEqual(Object.fromEntries(new URLSearchParams(search)), {
    theme: "dark",
    station: "/h/current/simplicial/ws/station/51302",
  });
});

// #263: a station whose engine name isn't its station.toml name. The window that opened on the flow starts it
// (?start=); that window, whose station still calls itself another name, must not start it again, nor offer to.
test("the window a switch started doesn't switch again when its station calls itself another name", () => {
  // the first window: opened on the file with no station yet, it switches
  assert.equal(otherWay({ auto: true, started: false }), "switch");
  // File › Open in a window on another station: asks first (E5)
  assert.equal(otherWay({ auto: false, started: false }), "ask");
  // the window the switch started (?start= and ?open=): the station says cpp-motor, the flow says motor
  const opening = fromSearch(
    `?${toSearch({ station: "ws://localhost:51303", open: { hub: "h", path: "a/motor.psf" }, start: { hub: "h", path: "motor.pst" } })}`,
  );
  const second = otherWay({ auto: !opening.start, started: !!opening.start });
  assert.notEqual(second, "switch", "would start another copy");
  assert.notEqual(second, "ask", "its Switch would start another copy");
  assert.equal(second, "started");
  const word = startedNote("motor", "motor", "cpp-motor");
  assert.match(word.text[0], /calls itself cpp-motor, not motor/);
});

// QA of Morph mode N2: Malachite's Open in Simplicial opens a window on the .psf with no station of its own; it switches
// to the station the flow points to (`use`), and the flow came up unsaved at once ("● tone · Simplicial"), so Back and
// close asked to save a flow nobody edited. Taken on the station it names, at its path, the flow is as it was saved.
test("a flow opened on the very station it names, at its path, isn't changed; another station or place makes it so", () => {
  const at: Place = { name: "scratchpad", where: "path", path: "scratchpad.pst" };
  const tone = { name: "scratchpad" };
  assert.equal(
    openedChanged({ use: true, made: tone, place: at, engine: "scratchpad" }),
    false,
    "a morph's Open in Simplicial",
  );
  assert.equal(openedChanged({ use: false, made: tone, place: at, engine: "scratchpad" }), false);
  assert.equal(
    openedChanged({ use: true, made: tone, place: { ...at, name: "cart-pole" }, engine: "cart-pole" }),
    true,
    "Use it: another station",
  );
  assert.equal(
    openedChanged({ use: true, made: tone, place: null, engine: "cart-pole" }),
    true,
    "Open on this station (#263)",
  );
  assert.equal(
    openedChanged({
      use: false,
      made: { name: "scratchpad", path: "old/scratchpad.pst" },
      place: { ...at, where: "workspace" },
      engine: "scratchpad",
    }),
    true,
    "found elsewhere than its path (E2): unsaved until saved",
  );
});

test("a flow's station header: the name, its version and sha256 when it has them, then the path when given", () => {
  const place = { where: "path", name: "cart", version: "0.2.0", sha256: "ab", path: "/h/cart.pst" } as Place;
  assert.deepEqual(refOf(place), { name: "cart", version: "0.2.0", sha256: "ab" });
  assert.deepEqual(Object.keys(refOf(place, "../cart.pst")), ["name", "version", "sha256", "path"]);
  assert.deepEqual(refOf({ name: "cart", version: "", sha256: undefined }, ""), { name: "cart", path: "" });
});

test("only an unqualified empty station ref maps to the shared scratchpad", () => {
  const empty = { name: "" };
  assert.deepEqual(sharedStation(empty), { name: "scratchpad" });
  for (const reference of [
    { name: "cart" },
    { name: "", path: "cart.pst" },
    { name: "", version: "1" },
    { name: "", sha256: "abc" },
    { name: "scratchpad", path: "station.pst" },
  ]) {
    assert.equal(sharedStation(reference), reference);
  }
});

test("guest package discovery requires a matching visible station", () => {
  const station = { name: "motor", version: "1", sha256: "a".repeat(64) };
  const path = "models/test.pst";
  const rows = [{ kind: "file" as const, path, station }];
  assert.deepEqual(sharedPackage(station, path, rows), { found: { where: "path", path, ...station } });
  assert.deepEqual(sharedPackage(station, undefined, rows), { found: { where: "path", path, ...station } });
  assert.equal(sharedPackage({ name: station.name, version: station.version }, undefined, rows), null);
  assert.equal(sharedPackage(station, path, []), null);
  assert.equal(sharedPackage(station, "other.pst", rows), null);
  for (const change of [{ name: "other" }, { version: "2" }, { sha256: "b".repeat(64) }])
    assert.equal(sharedPackage({ ...station, ...change }, path, rows), null);
  assert.equal(
    sharedPackage(station, undefined, [...rows, { kind: "file", path: "other/motor.pst", station: { ...station } }]),
    null,
    "an unqualified same-name reference must not choose one of several packages",
  );
  assert.equal(
    sharedPackage(station, "models/test.pst", [{ kind: "file", path, station: { ...station, sha256: undefined } }]),
    null,
    "the visible package digest is required",
  );
});
