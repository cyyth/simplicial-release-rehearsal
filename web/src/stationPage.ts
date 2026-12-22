// The station page's own rules (StationPage.tsx draws them; App.tsx supplies what it reads): which of a hub's flows are
// on a station, in what order, and what the station provides. Pure, so it is tested.
import type { HubEntry } from "./hubs.ts";
import { stem } from "./hubs.ts";
import type { BlockDef } from "./protocol.ts";

/** A flow of the open hub or folder, as the page lists it. */
export type FlowItem = {
  /** In the hub or folder, with `/`. */
  path: string;
  /** The file's name without .psf. */
  name: string;
  /** When it was last written (the listing's `mtime`, seconds since 1970); none when the listing has none. */
  at?: number;
  /** The flow open in this window. */
  open?: boolean;
};

const isFlow = (e: HubEntry) => e.kind === "file" && e.path.toLowerCase().endsWith(".psf");
const itemOf = (e: HubEntry): FlowItem => ({
  path: e.path,
  name: stem(e.path),
  ...(typeof e.mtime === "number" ? { at: e.mtime } : {}),
});

/** Newest first; a flow with no time after those with one, then by path, so that two with the same second keep one order. */
export function newestFirst<T extends FlowItem>(flows: readonly T[]): T[] {
  return [...flows].sort(
    (a, b) => (b.at ?? Number.NEGATIVE_INFINITY) - (a.at ?? Number.NEGATIVE_INFINITY) || a.path.localeCompare(b.path),
  );
}

/** The flows whose saved reference names the package at `pst` (hub path): the listing's `parent` is the .pst the
 *  reference resolves to in this hub or folder (hubs.cpp annotate), the one opening finds it by. */
export const flowsOnPackage = (rows: readonly HubEntry[], pst: string): FlowItem[] =>
  newestFirst(rows.filter((e) => isFlow(e) && e.parent === pst).map(itemOf));

/** The flows whose header names the scratchpad. A shared hub's older scratchpads saved no name at all (`{name: ""}`),
 *  which the shared page has always read as the scratchpad (stationLink.ts's sharedStation). */
export const flowsOnScratchpad = (rows: readonly HubEntry[], shared: boolean): FlowItem[] =>
  newestFirst(
    rows
      .filter((e) => isFlow(e) && (e.station?.name === "scratchpad" || (shared && e.station?.name === "")))
      .map(itemOf),
  );

/** The flow open in this window, first and marked, when it is one of `flows`; the rest as they were. */
export function openFirst(flows: readonly FlowItem[], openPath: string | undefined): FlowItem[] {
  const at = openPath === undefined ? -1 : flows.findIndex((f) => f.path === openPath);
  return at < 0 ? [...flows] : [{ ...flows[at]!, open: true }, ...flows.filter((_, i) => i !== at)];
}

/** One group of what a station provides: its label, its names, and how many more there are than shown. */
export type Provided = { label: "Blocks" | "Signals" | "Toolkits"; items: string[]; more: number };
const SHOWN = 24;
/** Packages every catalog has whether or not anyone chose them, so they are no toolkit to list: `group`, the In and Out
 *  blocks that let any flow group blocks (engine/toolkit/src/descriptor.cpp imports it without being asked). */
const ENGINE_PACKAGES: ReadonlySet<string> = new Set(["group"]);
const capped = (label: Provided["label"], all: string[]): Provided[] =>
  all.length ? [{ label, items: all.slice(0, SHOWN), more: Math.max(0, all.length - SHOWN) }] : [];
const once = (names: Iterable<string>) => [...new Set(names)];

/**
 * What a station provides, from the catalogue its hello sent (`state.blocks`). The scratchpad has no domain of its own:
 * it provides the toolkits (the packages its blocks come from). Any other station provides its own blocks and the
 * signals they read. Its own are the blocks of its domain's group: the group of the blocks its objects spawn (`linked`),
 * else the group named as the station is (`engine`); the toolkits it imports are the other groups. The signals are the
 * outputs of its probes and of the blocks its objects spawn.
 */
export function providesOf(blocks: readonly BlockDef[], engine: string, scratchpad: boolean): Provided[] {
  if (scratchpad)
    return capped("Toolkits", once(blocks.flatMap((b) => (b.group && !ENGINE_PACKAGES.has(b.group) ? [b.group] : []))));
  const domains = new Set([...blocks.filter((b) => b.linked && b.group).map((b) => b.group), engine]);
  const own = blocks.filter((b) => b.group !== undefined && domains.has(b.group));
  return [
    ...capped("Blocks", once(own.map((b) => b.label || b.type))),
    ...capped(
      "Signals",
      once(own.filter((b) => b.kind === "probe" || b.linked).flatMap((b) => b.outputs.map((o) => o.id))),
    ),
  ];
}

/** The scratchpad as the page names it; the station itself says `scratchpad`. */
export const SCRATCHPAD_NAME = "Scratchpad";

/** What the scratchpad is, under its name: the engine's own words for it (engine/scratchpad/scratchpad.cpp). */
export const SCRATCHPAD_LINE = "Built in. Flow and Board with the standard and installed toolkits.";
