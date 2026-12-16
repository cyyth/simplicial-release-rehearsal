// The e2e harness's DevTools calls never wait for ever: a call the browser doesn't answer fails, naming it, and so do
// the calls in flight when it closes. A hang there kept a timed-out test's station, server and browser alive and the
// whole e2e step running until CI cancelled it (simplicial main at 4bb3783).
import assert from "node:assert/strict";
import net from "node:net";
import { test } from "node:test";
import { spawn } from "node:child_process";
import { browserEnd, cdpCalls, knowBrowser, port, sleep, stopAll, waitFor } from "./harness.ts";

test("a call the browser answers resolves with its answer; one it doesn't fails, naming it", async () => {
  const sent: string[] = [];
  const calls = cdpCalls((m) => sent.push(m), 50);
  const answered = calls.cmd("Runtime.evaluate", { expression: "1" });
  assert.equal(calls.receive({ id: JSON.parse(sent[0]).id, result: { result: { value: 1 } } }), true);
  assert.deepEqual((await answered).result, { result: { value: 1 } });
  await assert.rejects(
    calls.cmd("Runtime.evaluate", { expression: "new Promise(() => {})" }),
    /Runtime\.evaluate got no answer in 0\.05 s/,
  );
  assert.equal(calls.receive({ id: 99 }), false, "an event or a stale answer is not a call's");
});

test("the browser closing fails every call in flight", async () => {
  const calls = cdpCalls(() => {});
  const a = calls.cmd("Page.navigate", { url: "about:blank" }),
    b = calls.cmd("Runtime.evaluate");
  calls.closed();
  await assert.rejects(a, /closed its connection/);
  await assert.rejects(b, /closed its connection/);
});

test("the message of a call the browser left says how its process ended, and what it said (#241)", async () => {
  const calls = cdpCalls(() => {});
  const a = calls.cmd("Page.navigate", { url: "about:blank" });
  calls.closed(" (it was killed by SIGKILL). It said:\nout of memory");
  await assert.rejects(a, /closed its connection \(it was killed by SIGKILL\)\. It said:\nout of memory/);
  assert.equal(await browserEnd(spawn("true")), "", "a browser it doesn't know says nothing more");
  // a process killed by a signal, and one that is still there
  const dying = spawn(process.execPath, ["-e", "setInterval(() => {}, 1000)"], { stdio: "ignore" });
  knowBrowser(dying, () => "Fatal: no memory\n");
  await sleep(200);
  const was = browserEnd(dying);
  dying.kill("SIGKILL");
  assert.equal(await was, " (it was killed by SIGKILL). It said:\nFatal: no memory");
  const alive = spawn(process.execPath, ["-e", "setInterval(() => {}, 1000)"], { stdio: "ignore" });
  knowBrowser(alive, () => "");
  assert.equal(await browserEnd(alive, 50), " (its process is still running)");
  alive.kill();
});

test("stopAll ends every process, one that ignores SIGTERM too, and returns once they have ended", async () => {
  const node = (code: string) => spawn(process.execPath, ["-e", code], { stdio: "ignore" });
  const kids = [
    node("setInterval(() => {}, 1000)"),
    node("process.on('SIGTERM', () => {}); setInterval(() => {}, 1000)"),
  ];
  await sleep(300); // its SIGTERM handler set
  await stopAll(kids);
  assert.deepEqual(
    kids.map((k) => k.signalCode),
    ["SIGTERM", "SIGKILL"],
  );
});

test("waitFor returns once its check holds, takes a throw as not yet, and fails naming what it waited for", async () => {
  let n = 0;
  await waitFor("the third ask", () => {
    n++;
    if (n === 1) throw new Error("not up");
    return n >= 3;
  });
  assert.equal(n, 3);
  await assert.rejects(
    waitFor("nothing", () => false, 50, 10),
    /waited 0\.05 s for nothing/,
  );
});

test("port gives no port twice, and none that something listens on", async () => {
  const first = await port();
  const taken = net.createServer().listen(first + 1, "127.0.0.1");
  await new Promise((r) => taken.once("listening", r));
  try {
    const all = [first, await port(), await port()];
    assert.ok(!all.includes(first + 1), `${all} without the one in use, ${first + 1}`);
    assert.equal(new Set(all).size, 3, `${all} each once`);
  } finally {
    taken.close();
  }
});
