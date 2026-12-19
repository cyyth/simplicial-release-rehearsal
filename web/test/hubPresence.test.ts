import { test } from "node:test";
import assert from "node:assert/strict";
import { buildPresence, barPresence, presenceDiscs, filePeopleMap } from "../src/presence.ts";

test("group windows by identity and show namesakes separately in the bar and Files", () => {
  const a = { actor: "a", name: "Alex", color: 3, documents: ["a.psf"], online: true, lostAt: 0 };
  const b = { ...a, actor: "b", color: 4 };
  const people = buildPresence("me", "a.psf", [a, a, b, { ...a, documents: ["b.psf"] }, { ...a, actor: "me" }]);
  assert.equal(people.length, 3);
  assert.deepEqual(
    barPresence(presenceDiscs(people)).visible.map((r) => [r.disc.id, r.disc.color, r.disc.state]),
    [
      ["a", 3, "here"],
      ["b", 4, "here"],
    ],
  );
  const map = filePeopleMap(people);
  assert.equal(map["a.psf"].length, 2);
  assert.equal(map["b.psf"].length, 1);
});
test("hidden flows stay anonymous and offline people carry the server's disconnect time", () => {
  const peers = Array.from({ length: 6 }, (_, i) => ({
    actor: String(i),
    name: "Sam",
    color: 1,
    documents: [null],
    online: i !== 0,
    lostAt: 123,
  }));
  const people = buildPresence("me", null, peers);
  const rows = presenceDiscs(people);
  assert.equal(people[0].since, 123);
  assert.equal(rows[1].place, "In the hub");
  assert.equal(rows[1].flow, undefined);
  assert.equal(Object.keys(filePeopleMap(people)).length, 0);
  assert.equal(barPresence(rows).visible.length, 4);
  assert.equal(barPresence(rows).overflow, 2);
});
