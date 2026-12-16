import assert from "node:assert/strict";
import { test } from "node:test";
import { candidates, othersScratchpad, toAddress } from "../src/stations.ts";

test("a typed address becomes a station's ws:// address", () => {
  assert.equal(toAddress("51302"), "ws://localhost:51302");
  assert.equal(toAddress(" lab-pc:51302 "), "ws://lab-pc:51302");
  assert.equal(toAddress("ws://10.0.0.2:51301/"), "ws://10.0.0.2:51301");
  assert.equal(toAddress("https://lab.example:443"), "wss://lab.example:443");
  assert.equal(toAddress("cart pole"), "");
  assert.equal(toAddress(""), "");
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
