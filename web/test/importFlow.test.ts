// Import a flow…'s rules (importFlow.ts): what a picked file is, whether its station is in the hub, and how a copy's
// place is worded.
import assert from "node:assert/strict";
import { test } from "node:test";
import { toEntries, type Row } from "../src/hubs.ts";
import { importedWhere, importName, readPicked, stationInHub, stationWords } from "../src/importFlow.ts";

const flow = (station: unknown) => JSON.stringify({ paperboat: 1, station, flow: { nodes: [], edges: [] } });
const hub = toEntries([
  { path: "stations", kind: "folder" },
  { path: "stations/MotorMSD.pst", kind: "file", station: { name: "MotorMSD", version: "0.3.1", sha256: "a" } },
  { path: "flows/notes.psf", kind: "file", station: { name: "Gearbox" } },
  { path: "stations/lathe", kind: "folder", station: { name: "Lathe", version: "0.4.0" } },
  { path: "stations/lathe/station.toml", kind: "file" },
] satisfies Row[]);

test("a picked flow is kept as it is, under a name with .psf", () => {
  const text = flow({ name: "MotorMSD", version: "0.3.1", sha256: "a", path: "../stations/MotorMSD.pst" });
  const picked = readPicked("Sweep.PSF", text);
  assert.equal(picked.text, text, "the copy is the file's own text");
  assert.equal(picked.name, "Sweep.psf");
  assert.deepEqual(picked.station, {
    name: "MotorMSD",
    version: "0.3.1",
    sha256: "a",
    path: "../stations/MotorMSD.pst",
  });
  assert.equal(
    readPicked("old.psf", JSON.stringify({ paperboat: 0, station: "cart-pole", flow: { nodes: [], edges: [] } }))
      .station.name,
    "cart-pole",
  );
});

test("a file that is no flow says why", () => {
  assert.throws(() => readPicked("notes.txt", "{}"), /not a \.psf/);
  assert.throws(() => readPicked("a.psf", "not json"), Error);
  assert.throws(() => readPicked("a.psf", JSON.stringify({ paperboat: 1 })), Error);
});

test("a name made of the file's: with .psf, never a path", () => {
  assert.equal(importName("a.psf"), "a.psf");
  assert.equal(importName("a b.PSF"), "a b.psf");
  assert.equal(importName("..\\x/y.psf"), "..xy.psf");
  assert.equal(importName(".psf"), "flow.psf");
});

test("its station is in the hub when a package of its name is, whatever the version; the scratchpad always is", () => {
  assert.equal(stationInHub({ name: "MotorMSD", version: "0.2.0", sha256: "z" }, hub, false), true);
  assert.equal(stationInHub({ name: "Gearbox", version: "0.2.0" }, hub, false), false, "a flow is no station");
  assert.equal(stationInHub({ name: "Pendulum" }, hub, false), false);
  assert.equal(
    stationInHub({ name: "Lathe", version: "0.9.0" }, hub, false),
    true,
    "a station folder is a station too",
  );
  assert.equal(stationInHub({ name: "scratchpad" }, [], false), true);
  assert.equal(stationInHub({ name: "" }, [], true), true, "a shared hub's nameless reference is the scratchpad's");
  assert.equal(stationInHub({ name: "" }, [], false), false);
});

test("where a copy went, and how its station is named", () => {
  assert.equal(importedWhere("Furuta Lab", "flows/sweep.psf"), "Furuta Lab/flows");
  assert.equal(importedWhere("Furuta Lab", "a/b/sweep.psf"), "Furuta Lab/a/b");
  assert.equal(importedWhere("Furuta Lab", "sweep.psf"), "Furuta Lab");
  assert.equal(stationWords({ name: "Gearbox", version: "0.2.0" }), "Gearbox 0.2.0");
});
