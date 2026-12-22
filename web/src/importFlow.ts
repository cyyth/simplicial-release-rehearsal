// Import a flow… (StationPage.tsx's key; App.tsx does the asking and the writing): a .psf from outside the hub is read
// whole, its station is looked for in the hub, then the hub's Save as picker puts a copy where the person chooses. These
// are the rules, pure, so they are tested: what the picked file is, and whether its station is in the hub.
import type { HubEntry } from "./hubs.ts";
import { parseFlow, stationOf } from "./project.ts";
import type { StationRef } from "./protocol.ts";
import { named, sharedStation } from "./stationLink.ts";

/** The picked file: its text as it is (the copy is written verbatim), the name Save as offers, and the station it names. */
export type Picked = { text: string; name: string; station: StationRef };

/** A .psf's name, with .psf: what a picked file's name is, or a name made of it; "flow.psf" for a name with nothing. */
export const importName = (fileName: string): string => {
  const stem = fileName
    .replace(/\.psf$/i, "")
    .replace(/[\\/]/g, "")
    .trim();
  return `${stem || "flow"}.psf`;
};

/** Read a picked file's text as a flow, or throw why it is none (the words of "Can't import x: …"). */
export function readPicked(fileName: string, text: string): Picked {
  if (!fileName.toLowerCase().endsWith(".psf")) throw new Error("It is not a .psf: Simplicial imports flows only.");
  const doc = parseFlow(text);
  return { text, name: importName(fileName), station: stationOf(doc) };
}

/**
 * Whether the picked flow's station is in the hub, as the hub listing has it: a .pst there or a station folder (a
 * folder with a station.toml) with the station's name (a different version or digest still counts: opening says so, E3
 * and E4), or the scratchpad, which every window has. `shared`: a shared hub's flow with no name at all is the
 * scratchpad's. A flow's own row carries its header's station too, so only these two kinds of row count.
 */
export function stationInHub(station: StationRef, rows: readonly HubEntry[], shared: boolean): boolean {
  const ref = shared ? sharedStation(station) : station;
  if (ref.name === "scratchpad") return true;
  return rows.some(
    (e) =>
      (e.kind === "folder" || (e.kind === "file" && e.path.toLowerCase().endsWith(".pst"))) &&
      e.station?.name === ref.name,
  );
}

/** The station as the toast names it: "Gearbox 0.2.0". */
export const stationWords = (station: StationRef): string => named(station);

/** Where a copy was saved, as the toast says it: "Furuta Lab/flows", or the hub's name for one at its top. */
export const importedWhere = (hub: string, path: string): string =>
  path.includes("/") ? `${hub}/${path.slice(0, path.lastIndexOf("/"))}` : hub;
