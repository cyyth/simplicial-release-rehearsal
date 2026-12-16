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

/** The route's body: the run's results by their name in the engine's cache, and what of them. `replace` says a file
 *  already there may be written over; without it the engine answers that the file exists and writes nothing. */
export function saveBody(spool: string, c: ResultsChoice, replace = false) {
  return {
    run: spool,
    ...(c.monitors ? { monitors: [...c.monitors] } : {}),
    ...(c.range ? { range: [...roundRange(c.range)] } : {}),
    parameters: c.parameters,
    ...(replace ? { replace: true } : {}),
  };
}

/** The digits a range is said and saved to: two past its length's first (0.8 s long: three). */
const rangeDigits = ([a, b]: readonly [number, number]) =>
  Math.max(0, Math.min(6, Math.ceil(-Math.log10(Math.max(b - a, 1e-9))) + 2));

/** A time range as the dialog says it and the file keeps it, never narrower than what is shown: the start rounded down,
 *  the stop up, to `rangeDigits`, a tiny excess ignored. The plot's own ends carry the scale's noise (0.4 as
 *  0.3999999999999999), which a file's start and stop must not. */
export function roundRange(range: readonly [number, number]): readonly [number, number] {
  const k = 10 ** rangeDigits(range);
  if ((range[1] - range[0]) * k < 10) return range; // too short for its digits (capped at six): it stays as it is
  const noise = 1e-6; // of a unit in the last digit
  return [Math.floor(range[0] * k + noise) / k, Math.ceil(range[1] * k - noise) / k];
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

/** The longest a file or folder name is on the disks the engine writes to, in bytes. */
const MAX_NAME = 255;

/** A name it takes: a path in the hub or folder (no `..`, not absolute), ending in .pbr. "" when it is fine. */
export function nameProblem(path: string): string {
  const p = path.trim();
  if (!p) return "Give it a name";
  // the engine takes `.pbr` only as it is written (a `.PBR` passed here and was refused there, #574)
  if (!/\.pbr$/.test(p)) return "A results file's name ends in .pbr";
  if (p.includes("\\")) return "Folders are named with /";
  if (p.startsWith("/") || /^[a-z]:/i.test(p) || p.split("/").some((part) => part === ".." || part === ""))
    return "A path in this folder or hub";
  if (p.split("/").some((part) => part.startsWith("."))) return "Not a hidden name";
  // a folder the engine keeps out of a hub or folder's files, whatever case a disk folds to
  if (p.split("/").some((part) => part.toLowerCase() === "node_modules")) return "Not in a node_modules folder";
  // a name of a disk is at most 255 bytes (what a letter takes in UTF-8 counts)
  if (p.split("/").some((part) => new TextEncoder().encode(part).length > MAX_NAME))
    return "Names have at most 255 bytes";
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
export function rangeText(range: readonly [number, number]): string {
  const [a, b] = roundRange(range);
  return `${a} – ${b} s`;
}

/** What the file carries beside the samples, in a line: "the flow as it ran, RK45 · dt 0.01 s settings, Simplicial
 *  0.6.0, the run's time". The flow goes in as the run was given it (a flow in the page has no file to hash), so no
 *  hash is claimed. */
export function carriesText(fidelity: string, version: string): string {
  return ["the flow as it ran", fidelity && `${fidelity} settings`, `Simplicial ${version}`, "the run's time"]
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
