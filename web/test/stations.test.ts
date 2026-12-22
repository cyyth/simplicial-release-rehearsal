import assert from "node:assert/strict";
import { test } from "node:test";
import {
  candidates,
  connectedSharedScratchpad,
  othersScratchpad,
  sameRunningStation,
  sharedPackageChoices,
  sharedStationChoices,
  stationPortOf,
  toAddress,
} from "../src/stations.ts";

test("a typed address becomes a station's ws:// address", () => {
  assert.equal(toAddress("51302"), "ws://localhost:51302");
  assert.equal(toAddress(" lab-pc:51302 "), "ws://lab-pc:51302");
  assert.equal(toAddress("ws://10.0.0.2:51301/"), "ws://10.0.0.2:51301");
  assert.equal(toAddress("https://lab.example:443"), "wss://lab.example:443");
  assert.equal(toAddress("cart pole"), "");
  assert.equal(toAddress(""), "");
});

test("station ports come from the right desktop or hub-scoped address", () => {
  assert.equal(stationPortOf("ws://localhost:51302", false), 51302);
  assert.equal(stationPortOf("/h/current/simplicial/ws/station/51303", true), 51303);
  assert.equal(stationPortOf("ws://localhost:51302", true), 0);
  assert.equal(stationPortOf("/h/current/simplicial/ws/station/70000", true), 0);
});

test("an unavailable shared catalogue keeps only a hello-confirmed hub scratchpad", () => {
  const base = "/h/synthetic/simplicial";
  const url = `${base}/ws/station/51305`;
  const connectedRun = connectedSharedScratchpad(true, "scratchpad", url, base);
  assert.deepEqual(connectedRun, { engine: "scratchpad", port: 51305 });
  const connected = { url, name: "scratchpad", port: 51305 };
  assert.deepEqual(sharedStationChoices(null, connected), [connected]);
  assert.deepEqual(sharedStationChoices([], connected), [], "an available empty catalogue is authoritative");
  assert.deepEqual(sharedStationChoices(null, { ...connected, name: "motor" }), []);
  assert.equal(connectedSharedScratchpad(false, "scratchpad", url, base), undefined);
  assert.equal(connectedSharedScratchpad(true, "motor", url, base), undefined);
  assert.equal(connectedSharedScratchpad(true, "scratchpad", "ws://localhost:51305", base), undefined);
  assert.equal(
    connectedSharedScratchpad(true, "scratchpad", `${base}/ws/station/51305`, "/h/another/simplicial"),
    undefined,
  );
});

test("it looks at the recent stations first, then the local ports, each once", () => {
  const c = candidates(["ws://lab-pc:51302", "ws://localhost:51302"]);
  assert.deepEqual(c.slice(0, 3), ["ws://lab-pc:51302", "ws://localhost:51302", "ws://localhost:51301"]);
  assert.equal(c.filter((u) => u === "ws://localhost:51302").length, 1);
  assert.equal(c.at(-1), "ws://localhost:51312");
});

test("a scratchpad this Simplicial has no record of is another's; any other station, or one elsewhere, isn't", () => {
  const ours = [{ engine: "scratchpad", port: 51301 }];
  const on = (url: string, name = "scratchpad") => ({ url, name });
  assert.equal(othersScratchpad(on("ws://localhost:51301"), ours), false);
  assert.equal(othersScratchpad(on("ws://localhost:51301"), []), true);
  // what listens with no record is listed as "paperboat" (records.cpp's probe)
  assert.equal(othersScratchpad(on("ws://localhost:51301"), [{ engine: "paperboat", port: 51301 }]), true);
  assert.equal(othersScratchpad(on("ws://127.0.0.1:51302"), ours), true);
  assert.equal(othersScratchpad(on("ws://localhost:51302", "cart"), ours), false);
  assert.equal(othersScratchpad(on("ws://lab-pc:51301"), ours), false);
  assert.equal(othersScratchpad(on("ws://localhost:51301"), null), false, "no server to ask");
});

test("shared package identity includes path, name, version and digest", () => {
  const first = { engine: "motor", port: 51302, path: "packages/one.pst", version: "1", sha256: "a".repeat(64) };
  const sameName = { ...first, port: 51303, path: "packages/two.pst", version: "2", sha256: "b".repeat(64) };
  assert.equal(
    sameRunningStation(first, { name: "motor", path: "packages/one.pst", version: "1", sha256: "a".repeat(64) }),
    true,
  );
  assert.equal(
    sameRunningStation(sameName, { name: "motor", path: "packages/one.pst", version: "1", sha256: "a".repeat(64) }),
    false,
  );
  assert.equal(
    sameRunningStation(first, { name: "motor", path: "packages/one.pst", version: "2", sha256: "a".repeat(64) }),
    false,
  );
  assert.equal(
    sameRunningStation(first, { name: "motor", path: "packages/one.pst", version: "1", sha256: "b".repeat(64) }),
    false,
  );
  assert.equal(sameRunningStation({ engine: "scratchpad", port: 51301 }, { name: "scratchpad" }), true);
  assert.equal(
    sameRunningStation({ engine: "scratchpad", port: 51301, path: "scratchpad.pst" }, { name: "scratchpad" }),
    false,
  );
});

test("shared selection combines fresh visible packages with active stations by exact identity", () => {
  const rows = [
    {
      kind: "file" as const,
      path: "stations/one.pst",
      station: { name: "motor", version: "1", sha256: "a".repeat(64) },
    },
    {
      kind: "file" as const,
      path: "stations/two.pst",
      station: { name: "motor", version: "1", sha256: "b".repeat(64) },
    },
    { kind: "file" as const, path: "stations/broken.pst", station: { name: "motor", version: "1" } },
    { kind: "file" as const, path: "../outside.pst", station: { name: "motor", version: "1", sha256: "c".repeat(64) } },
    {
      kind: "folder" as const,
      path: "stations/folder.pst",
      station: { name: "motor", version: "1", sha256: "d".repeat(64) },
    },
  ];
  const running = [
    {
      url: "/h/synthetic/simplicial/ws/station/51302",
      name: "motor",
      port: 51302,
      path: "stations/one.pst",
      version: "1",
      sha256: "a".repeat(64),
    },
  ];
  assert.deepEqual(sharedPackageChoices(rows, running), [
    { name: "motor", path: "stations/two.pst", version: "1", sha256: "b".repeat(64) },
  ]);
  assert.deepEqual(sharedPackageChoices(rows, []), [
    { name: "motor", path: "stations/one.pst", version: "1", sha256: "a".repeat(64) },
    { name: "motor", path: "stations/two.pst", version: "1", sha256: "b".repeat(64) },
  ]);
});
