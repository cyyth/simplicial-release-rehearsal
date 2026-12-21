import assert from "node:assert/strict";
import { test } from "node:test";
import { parseStartedStation } from "../src/stationRouting.ts";

test("a shared station start accepts the gateway's port-only response", () => {
  assert.deepEqual(parseStartedStation({ port: 51302 }, true), { port: 51302 });
  assert.deepEqual(parseStartedStation({ port: 51302, url: "ws://host:51302" }, true), { port: 51302 });
  for (const port of [0, -1, 70000, 51302.5, "51302"]) assert.throws(() => parseStartedStation({ port }, true));
});

test("desktop station starts keep requiring their local response address", () => {
  assert.throws(() => parseStartedStation({ port: 51302 }, false));
  assert.deepEqual(
    parseStartedStation({ port: 51302, url: "http://localhost:51302", ws: "ws://localhost:51302" }, false),
    { port: 51302, url: "http://localhost:51302", ws: "ws://localhost:51302" },
  );
});
