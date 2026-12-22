// The flow the window's address asks for (src/openOnStart.ts): when it opens, and the address after.
import assert from "node:assert/strict";
import { test } from "node:test";
import { afterOpen, namesWholePath, openNow, startupTarget, wholePathIn } from "../src/openOnStart.ts";
import { fromSearch } from "../src/stationLink.ts";

const open = { path: "flows/cart.psf" };
const waiting = { booted: false, engine: "", starter: undefined };
const ready = { booted: true, engine: "cart", starter: { nodes: [] } };

test("nothing to open: never", () => {
  assert.equal(openNow({ station: "ws://h:1" }, ready), null);
});

test("on a window's own station: once it has said hello and sent its starter", () => {
  const a = { station: "ws://h:1", open };
  assert.equal(openNow(a, waiting), null);
  assert.equal(openNow(a, { ...ready, starter: undefined }), null);
  assert.equal(openNow(a, { ...ready, booted: false }), null);
  assert.deepEqual(openNow(a, ready), { first: false });
  assert.deepEqual(openNow({ start: { name: "cart" }, open }, ready), { first: false });
});

test("no station of its own, or none at all: at once; with none named, to the flow's own station", () => {
  assert.deepEqual(openNow({ open }, waiting), { first: true });
  assert.deepEqual(openNow({ open, nostation: true }, waiting), { first: false });
});

test("the address after: the flow asked for once; without a station it stays", () => {
  assert.equal(
    afterOpen({ station: "ws://h:1", open, use: true }, "?station=ws://h:1&open=flows/cart.psf"),
    "?station=ws%3A%2F%2Fh%3A1",
  );
  const kept = new URLSearchParams(afterOpen({ open: { hub: "h", path: "f.psf" }, nostation: true }, "?other=1"));
  assert.ok(kept.has("nostation"));
  assert.ok(kept.get("open")?.includes("f.psf"));
  assert.equal(kept.get("other"), "1");
});

test("package links start the station in the served folder or the explicitly named hub", () => {
  const target = (query: string) => {
    const file = fromSearch(query).open;
    assert.ok(file);
    return startupTarget(file, { kind: "folder", root: "/demo" });
  };
  assert.deepEqual(target("?open=Cart.pst"), { station: { folder: "/demo", path: "Cart.pst" } });
  assert.deepEqual(target("?open=h_demo%3ACart.pst"), { station: { hub: "h_demo", path: "Cart.pst" } });
  assert.deepEqual(target("?open=Cart.pst.psf"), { flow: { folder: "/demo", path: "Cart.pst.psf" } });
  assert.throws(() => startupTarget({ path: "Cart.pst" }, null), /no folder open/);
});

test("a file named by its whole path, in no hub, makes its folder the workspace; a path in a hub or folder does not", () => {
  assert.equal(namesWholePath({ path: "/home/ada/lab/MotorMSD.pst" }), true);
  assert.equal(namesWholePath({ path: "~/lab/MotorMSD.pst" }), true);
  assert.equal(namesWholePath({ path: "C:\\lab\\MotorMSD.pst" }), true);
  assert.equal(namesWholePath({ path: "stations/MotorMSD.pst" }), false);
  assert.equal(namesWholePath({ hub: "furuta", path: "/stations/MotorMSD.pst" }), false, "a hub's own path is its own");
});

test("a whole path moves no workspace that is open: with none it is the file's folder, with one it must be inside it", () => {
  const lab = { root: "/home/ada/lab" };
  assert.deepEqual(wholePathIn("/home/ada/other/MotorMSD.pst", null), { set: true }, "none open: the server sets it");
  assert.deepEqual(wholePathIn("/home/ada/lab/stations/MotorMSD.pst", lab), { path: "stations/MotorMSD.pst" });
  assert.deepEqual(wholePathIn("/home/ada/lab/MotorMSD.pst", { root: "/home/ada/lab/" }), { path: "MotorMSD.pst" });
  assert.equal(wholePathIn("/home/ada/other/MotorMSD.pst", lab), null, "outside it: refused");
  assert.equal(wholePathIn("/home/ada/lab-two/MotorMSD.pst", lab), null, "a folder that only starts with its name");
  assert.equal(wholePathIn("/home/ada/lab", lab), null, "the folder itself is no file");
  assert.equal(wholePathIn("/home/ada/lab/../other/MotorMSD.pst", lab), null, "climbing out of it");
  assert.equal(wholePathIn("/home/ada/lab/stations/./MotorMSD.pst", lab), null);
  assert.equal(wholePathIn("~/lab/MotorMSD.pst", lab), null, "a ~ path is not told apart from another's");
  assert.deepEqual(wholePathIn("C:\\Lab\\stations\\MotorMSD.pst", { root: "c:\\lab" }), {
    path: "stations/MotorMSD.pst",
  });
});
