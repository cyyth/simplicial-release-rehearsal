// Save results… (simplicial#466, the results format's stage 11): what the dialog offers and what it asks the engine to
// write. The engine writes the file from the run's results as it kept them (every sample, nothing thinned:
// results_sink.cpp, POST /__paperboat/results/save); the page only says which monitors, which time and whether the
// flow's variables and the station's props go with them. Pure, so tested on its own.
import type { RunState } from "./engine.ts";

/** What the dialog chose. `monitors`: null for every monitor; `range`: null for the whole run. */
export type ResultsChoice = {
  path: string;
  monitors: readonly string[] | null;
  range: readonly [number, number] | null;
  parameters: boolean;
};

/** The route's body: the run's results by their name in the engine's cache, and what of them. */
export function saveBody(spool: string, c: ResultsChoice) {
  return {
    run: spool,
    ...(c.monitors ? { monitors: [...c.monitors] } : {}),
    ...(c.range ? { range: [c.range[0], c.range[1]] } : {}),
    parameters: c.parameters,
  };
}

/** Why Save results… can't run now, in the page's words; "" when it can. */
export function whyNoResults(
  run: RunState | null,
  opts: { running: boolean; root: boolean; readOnly: string },
): string {
  if (opts.running) return "A run is in progress: save its results when it ends";
  if (!run) return "Run the flow first";
  if (!run.results) return "This run's results weren't kept";
  if (opts.readOnly) return opts.readOnly;
  if (!opts.root) return "Open a folder or hub to save into";
  return "";
}

/** The name it offers: runs/<the flow's name>.pbr, or runs/results.pbr for a flow not saved yet. */
export function resultsName(flowPath: string | null | undefined): string {
  const name = (flowPath ?? "").slice((flowPath ?? "").lastIndexOf("/") + 1).replace(/\.psf$/i, "");
  return `runs/${name || "results"}.pbr`;
}

/** A name it takes: a path in the hub or folder (no `..`, not absolute), ending in .pbr. "" when it is fine. */
export function nameProblem(path: string): string {
  const p = path.trim();
  if (!p) return "Give it a name";
  if (!/\.pbr$/i.test(p)) return "A results file's name ends in .pbr";
  if (p.startsWith("/") || /^[a-z]:/i.test(p) || p.split(/[\\/]/).some((part) => part === ".." || part === ""))
    return "A path in this folder or hub";
  if (p.split(/[\\/]/).some((part) => part.startsWith("."))) return "Not a hidden name";
  return "";
}

const many = (n: number, one: string, more = `${one}s`) => `${n} ${n === 1 ? one : more}`;

/** "3 · 6 signals · 2 rates": the monitors, and what the engine kept of them. */
export function everyText(monitors: number, results: RunState["results"]): string {
  return [String(monitors), ...(results ? [many(results.signals, "signal"), many(results.tables, "rate")] : [])].join(
    " · ",
  );
}

/** "0.8 – 1.6 s": a time range as the dialog says it. */
export function rangeText([a, b]: readonly [number, number]): string {
  const digits = Math.max(0, Math.min(6, Math.ceil(-Math.log10(Math.max(b - a, 1e-9))) + 2));
  const f = (x: number) => String(+x.toFixed(digits));
  return `${f(a)} – ${f(b)} s`;
}

/** What the file carries beside the samples, in a line: "flow and station hashes, RK45 · dt 0.01 s, Simplicial 0.6.0,
 *  the run's time". */
export function carriesText(fidelity: string, version: string): string {
  return ["flow and station hashes", fidelity && `${fidelity} settings`, `Simplicial ${version}`, "the run's time"]
    .filter(Boolean)
    .join(", ");
}

/** What the toast says it holds: "every monitor, the whole run", "2 monitors, 0.8 – 1.6 s". */
export function savedText(c: ResultsChoice): string {
  return [
    c.monitors ? many(c.monitors.length, "monitor") : "every monitor",
    c.range ? rangeText(c.range) : "the whole run",
  ].join(", ");
}
