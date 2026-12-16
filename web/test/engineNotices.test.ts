import assert from "node:assert/strict";
import { test } from "node:test";
import { engineListen, makeMachine } from "../src/engineNotices.ts";
import type { ClientMsg, ServerMsg } from "../src/protocol.ts";

// a station's messages to the page, by hand
const station = () => {
  const listeners = new Set<(m: ServerMsg) => void>();
  return {
    subscribe: (l: (m: ServerMsg) => void) => (listeners.add(l), () => void listeners.delete(l)),
    say: (m: ServerMsg) => listeners.forEach((l) => l(m)),
    size: () => listeners.size,
  };
};

test("the station's engine events reach the kit's hook as a server's runtime events, and no other message does", () => {
  const s = station();
  const heard: unknown[] = [];
  const stop = engineListen(s.subscribe)((m) => heard.push(m));
  s.say({ type: "engine.event", event: { event: "engine.starting" } });
  s.say({ type: "log", level: "info", text: "x" });
  assert.deepEqual(heard, [{ type: "runtime", event: { event: "engine.starting" } }]);
  stop();
  assert.equal(s.size(), 0);
});

test("making the machine asks the station once, ends with its machine.done, and says its words when it failed", async () => {
  const s = station();
  const sent: ClientMsg[] = [];
  const made = makeMachine(s.subscribe, (m) => sent.push(m));
  assert.deepEqual(sent, [{ type: "engine.machine" }]);
  s.say({ type: "engine.event", event: { event: "machine.progress", line: "Downloading" } }); // not its end
  assert.equal(s.size(), 1);
  s.say({ type: "engine.event", event: { event: "machine.done", ok: true } });
  await made;
  assert.equal(s.size(), 0);

  const failed = makeMachine(s.subscribe, (m) => sent.push(m));
  s.say({ type: "engine.event", event: { event: "machine.done", ok: false, error: "paperboat: no network" } });
  await assert.rejects(failed, /paperboat: no network/);
  const unsaid = makeMachine(s.subscribe, (m) => sent.push(m));
  s.say({ type: "engine.event", event: { event: "machine.done", ok: false } });
  await assert.rejects(unsaid, /the machine wasn't made/);
});
