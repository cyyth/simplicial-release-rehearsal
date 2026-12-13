// End to end, without a browser: a Chromium that dies on start (QA's "Socket path too long", when the sandbox's real
// path is long) is reported with what it said and how it ended, at once, not as a bare "the browser didn't start" after
// a minute of waiting. Real Chromium dies of SIGABRT with a stack dump of a few thousand bytes after its FATAL line.
import assert from "node:assert/strict";
import fs from "node:fs";
import path from "node:path";
import { test } from "node:test";
import { connect, port, spawnBrowser, tempDir } from "./harness.ts";

const FATAL = "[1:1:FATAL:process_singleton_posix.cc:315] Socket path too long: $TMPDIR/SingletonSocket";

/** Starts a stand-in `chrome` made of `body` and returns the message `connect` fails with, and how long it took. */
async function startFails(body: string) {
  const tmp = tempDir("browser-start");
  const fake = path.join(tmp, "chrome");
  fs.writeFileSync(fake, `#!/bin/sh\n${body}\n`, { mode: 0o755 });
  const was = process.env.CHROME;
  process.env.CHROME = fake;
  const started = Date.now();
  try {
    const debug = port();
    spawnBrowser(tmp, debug);
    const e = await connect(debug).then(
      () => assert.fail("the stand-in browser cannot have started"),
      (e: Error) => e,
    );
    assert.ok(Date.now() - started < 20_000, "it fails when the browser ends, not after a minute");
    return e.message;
  } finally {
    if (was === undefined) delete process.env.CHROME;
    else process.env.CHROME = was;
    fs.rmSync(tmp, { recursive: true, force: true });
  }
}

test("a browser that cannot start says why", async () => {
  const message = await startFails(`echo "${FATAL}" >&2\nexit 133`);
  assert.match(message, /the browser didn't start \(it exited with 133\)/);
  assert.match(message, /Socket path too long/);
});

test("a browser that aborts with a long stack dump says how it ended and keeps the FATAL line", async () => {
  const message = await startFails(
    [
      `echo "${FATAL}" >&2`,
      // some 9000 bytes of frames after it, more than the harness keeps whole
      `i=0; while [ $i -lt 150 ]; do echo "#$i 0x564e07a485cd (/opt/chrome/chrome+0xc6ea5cc) frame frame frame frame" >&2; i=$((i+1)); done`,
      `echo "[end of stack trace]" >&2`,
      `kill -ABRT $$`,
    ].join("\n"),
  );
  assert.match(message, /the browser didn't start \(it was killed by SIGABRT\)/);
  assert.match(message, /Socket path too long/, "the head of what it said is kept");
  assert.match(message, /\[end of stack trace\]/, "and its tail");
  assert.ok(message.length < 5000, `the message is cut (${message.length} chars)`);
});
