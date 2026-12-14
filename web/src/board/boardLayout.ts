// The Board's layout in Simplicial: the grid, its sizes, Arrange's moves, decorations and tabs are the kit's
// (@paperboatlab/ui/board, layout as plain data in and out); what is Simplicial's is what a card is (a monitor block on
// the Flow) and where the layout is kept: in the project, so arranging marks the flow changed and Save writes it in
// the .psf (`board`). Before the layout moved into the flow file, the browser kept one per station
// (`paperboat.board:<station>`); a flow that has none reads it once, and it is removed.
import { readStored, writeStored } from "@paperboatlab/ui";
import type { BoardCard, Size } from "@paperboatlab/ui/board";
import { useState } from "react";
import type { BoardLayout, ParamValue } from "../protocol.ts";

export type { Size } from "@paperboatlab/ui/board";

/** A monitor on the Flow canvas: what the grid needs to place its instrument (the kit's card), and what it shows. */
export type Monitor = BoardCard & {
  kind: string;
  /** Its block's palette group: the toolkit package it comes from, named when its face isn't loaded (paperboat#452). */
  group?: string;
  /** Where its block sits on the Flow: the automatic order reads it left to right, then top to bottom. */
  x: number;
  y: number;
  params?: Record<string, ParamValue>;
  /** The size its instrument opens at: the toolkit that provides the instrument says (a readout is a card, a plot is
   *  read at a glance, a picture is studied). Absent: normal. */
  size?: Size;
  /** Its inputs, and what is wired into each ("plant.θ", its unit). */
  inputs?: string[];
  sources?: Record<string, { label: string; unit?: string }>;
};

/** Where the browser kept a station's layout before it moved into the flow file. */
const browserKey = (station: string) => `paperboat.board:${station}`;

/** The layout the browser kept for `station` before it moved into the flow file, removed as it is taken: a flow that has
 *  no layout of its own reads it once. Undefined when there is none (or no station). */
export function takeBrowserLayout(station: string): BoardLayout | undefined {
  if (!station) return undefined;
  const key = browserKey(station);
  const kept = readStored(key, (v): v is BoardLayout => !!v && Array.isArray((v as BoardLayout).instruments));
  writeStored(key, undefined);
  return kept;
}

/** The layout a flow opens with: its own, else the browser's old copy for its station (`fromBrowser`: the flow then has
 *  a change to save). */
export function openingLayout(
  own: BoardLayout | undefined,
  station: string,
): { layout: BoardLayout | undefined; fromBrowser: boolean } {
  if (own) return { layout: own, fromBrowser: false };
  const kept = takeBrowserLayout(station);
  return { layout: kept, fromBrowser: !!kept };
}

/** The Board's layout, held in the project: the flow's own (`custom`), else the station's (`given`). `set` changes the
 *  flow's (undefined: back to the station's); the project takes it from there (unsaved until Save writes the .psf). */
export function useBoardLayout(given: BoardLayout | undefined) {
  const [own, set] = useState<BoardLayout | undefined>();
  return { layout: own ?? given, custom: own, set };
}
