// node --import ./web/scripts/kit.ts web/scripts/results-read.ts <file.pbr>...: a run's results, written by the engine (paperboat::pbr), read back
// by the kit's TypeScript reader (@paperboatlab/ui/results, simplicial#465): the container whole, its hashes right,
// every table's rows as its manifest counts them and as wide as its columns, and its events, parameters and log.
// CI runs it on engine/bench/results/*.pbr; the browser tests (web/e2e/results.test.ts) on a file Save results wrote,
// with --json: a line per file of what it holds (its signals, rows, run span and parameters' kinds).
import fs from "node:fs";
import { readResults } from "@paperboatlab/ui/results";

const json = process.argv.includes("--json");
const files = process.argv.slice(2).filter((a) => a !== "--json");
if (files.length === 0) {
  console.error("usage: node --import ./web/scripts/kit.ts web/scripts/results-read.ts [--json] <file.pbr>...");
  process.exit(2);
}

let failed = false;
for (const file of files) {
  const fail = (why: string) => {
    console.error(`${file}: ${why}`);
    failed = true;
  };
  const r = await readResults(new Uint8Array(fs.readFileSync(file)));
  if (r.opens !== "kind") fail(`opens as a ${r.opens} only`);
  if (r.pbr.state !== "complete") fail(`its state is ${r.pbr.state}`);
  if (r.unknown.length > 0) fail(`a results 1.0 reader doesn't know: ${r.unknown.join(", ")}`);
  for (const part of r.pbr.parts) {
    if (!part.listed) continue;
    const hash = await r.pbr.check(part.path);
    if (hash !== "ok") fail(`${part.path}: its hash is ${hash}`);
  }
  if (r.tables.length === 0) fail("no table");
  let rows = 0;
  for (const t of r.tables) {
    const width = r.columns(t.id).length;
    let n = 0;
    for await (const row of r.rows(t.id)) {
      if (row.length !== width) fail(`${t.id}: a row of ${row.length} cells, not ${width}`);
      n++;
    }
    if (n === 0) fail(`${t.id}: no row`);
    if (t.rows !== undefined && t.rows !== n) fail(`${t.id}: ${n} rows, the manifest says ${t.rows}`);
    rows += n;
  }
  const events = await r.events();
  const parameters = await r.parameters();
  const log = await r.log();
  if (events.length === 0) fail("no event (a finished run has its stop)");
  if (parameters.length === 0) fail("no parameter");
  if (json) {
    const run = (r.manifest.results as { run?: { start?: unknown; stop?: unknown } } | undefined)?.run;
    console.log(
      JSON.stringify({
        file,
        signals: r.signals.map((s) => s.id),
        tables: r.tables.length,
        rows,
        start: run?.start,
        stop: run?.stop,
        parameters: [...new Set(parameters.map((p) => p.kind))].sort(),
      }),
    );
  } else
    console.log(
      `${file}: ${r.tables.length} table(s), ${rows} rows, ${events.length} events, ${parameters.length} parameters, ` +
        `${log.length} log lines`,
    );
}
process.exit(failed ? 1 : 0);
