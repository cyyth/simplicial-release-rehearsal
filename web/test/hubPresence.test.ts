import { test } from "node:test";
import assert from "node:assert/strict";
import { buildPresence, barPresence, presenceDiscs, peopleMenuRows, filePeopleMap } from "../src/presence.ts";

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

test("PeopleMenu rows retain actor identity, location, lost wording and disabled destinations", () => {
  const people = buildPresence("me", "here.psf", [
    { actor: "actor-1", name: "Alex", color: 2, documents: ["here.psf"], online: true, lostAt: 0 },
    { actor: "actor-1", name: "Alex", color: 2, documents: ["there.psf"], online: true, lostAt: 0 },
    { actor: "actor-2", name: "Alex", color: 5, documents: [null], online: false, lostAt: 123 },
  ]);
  const rows = peopleMenuRows(people);
  assert.deepEqual(
    rows.slice(0, 2).map(({ personId, path, place, disc }) => [personId, path, place, disc.id, disc.color]),
    [
      ["actor-1", "here.psf", "here.psf", "actor-1", 2],
      ["actor-1", "there.psf", "there.psf", "actor-1", 2],
    ],
  );
  assert.equal(new Set(rows.map((row) => row.key)).size, rows.length);
  assert.equal(rows[2].personId, "actor-2");
  assert.equal(rows[2].path, undefined);
  assert.match(rows[2].place, /^Disconnected/);
  assert.equal(rows[2].disc.state, "lost");
  assert.ok(rows[2].disc.label?.includes("Disconnected"));
});
