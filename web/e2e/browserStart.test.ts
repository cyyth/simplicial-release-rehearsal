// End to end, without a browser: a Chromium that dies on start (QA's "Socket path too long", when the sandbox's real
// path is long) is reported with what it said and how it ended, at once, not as a bare "the browser didn't start" after
// a minute of waiting.
import assert from "node:assert/strict";
import fs from "node:fs";
import path from "node:path";
import { test } from "node:test";
import { connect, port, spawnBrowser, tempDir } from "./harness.ts";

test("a browser that cannot start says why", async () => {
  const tmp = tempDir("browser-start");
  const fake = path.join(tmp, "chrome");
  fs.writeFileSync(
    fake,
    `#!/bin/sh\necho "[1:1:FATAL:process_singleton_posix.cc:315] Socket path too long: $TMPDIR/SingletonSocket" >&2\nexit 133\n`,
    { mode: 0o755 },
  );
  const was = process.env.CHROME;
  process.env.CHROME = fake;
  const started = Date.now();
  try {
    const debug = port();
    spawnBrowser(tmp, debug);
    await assert.rejects(connect(debug), (e: Error) => {
      assert.match(e.message, /the browser didn't start \(it exited with 133\)/);
      assert.match(e.message, /Socket path too long/);
      return true;
    });
    assert.ok(Date.now() - started < 20_000, "it fails when the browser ends, not after a minute");
  } finally {
    if (was === undefined) delete process.env.CHROME;
    else process.env.CHROME = was;
    fs.rmSync(tmp, { recursive: true, force: true });
  }
});
