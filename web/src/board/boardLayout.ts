// The Board's layout in Simplicial: the grid, its sizes, Arrange's moves, decorations and tabs are the kit's
// (@paperboatlab/ui/board, layout as plain data in and out); what is Simplicial's is what a card is (a monitor block on
// the Flow) and where the layout is kept: in the project, so arranging marks the flow changed and Save writes it in
// the .psf (`board`). Before the layout moved into the flow file, the browser kept one per station
// (`paperboat.board:<station>`); a flow that has none, and has monitors it names, reads it, and it is removed when
// that flow is saved.
import { writeStored } from "@paperboatlab/ui";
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

const isObject = (v: unknown): v is Record<string, unknown> => !!v && typeof v === "object" && !Array.isArray(v);
const isNumber = (v: unknown): v is number => typeof v === "number" && Number.isFinite(v);
/** A whole number of cells, one or more. */
const isCells = (v: unknown): v is number => isNumber(v) && Number.isInteger(v) && v >= 1;
const isPair = (v: unknown, one: (n: unknown) => boolean = isNumber) =>
  Array.isArray(v) && v.length === 2 && v.every(one);
const SIZES = ["compact", "normal", "large", "xlarge"];
const KINDS = ["section", "hline", "vline", "label", "console", "station", "controls"];
const optional = (v: unknown, ok: (x: unknown) => boolean) => v === undefined || ok(v);

/** The layout `raw` holds (a `board` key read from a file, or the browser's copy), or null when it is not one: the page
 *  must not draw from a shape the grid can't place (a span of 0, a decoration that is null, an instrument that is
 *  text). What it doesn't know (a field a later Simplicial added) it leaves be. */
export function readLayout(raw: unknown): BoardLayout | null {
  if (!isObject(raw)) return null;
  const { columns, instruments, tabs, decorations } = raw;
  if (!optional(columns, isNumber)) return null;
  if (!optional(tabs, (t) => Array.isArray(t) && t.every((x) => typeof x === "string"))) return null;
  const instrument = (i: unknown) =>
    isObject(i) &&
    typeof i.block === "string" &&
    optional(i.size, (x) => typeof x === "string" && SIZES.includes(x)) &&
    optional(i.at, (x) => isPair(x)) &&
    optional(i.span, (x) => isPair(x, isCells)) &&
    optional(i.tab, (x) => typeof x === "string") &&
    optional(i.settings, isObject);
  if (!optional(instruments, (l) => Array.isArray(l) && l.every(instrument))) return null;
  const decoration = (d: unknown) =>
    isObject(d) &&
    typeof d.kind === "string" &&
    KINDS.includes(d.kind) &&
    isPair(d.at) &&
    optional(d.text, (x) => typeof x === "string") &&
    optional(d.span, (x) => isCells(x) || isPair(x, isCells)) &&
    optional(d.style, (x) => x === "heading" || x === "note") &&
    optional(d.tab, (x) => typeof x === "string");
  if (!optional(decorations, (l) => Array.isArray(l) && l.every(decoration))) return null;
  return raw as BoardLayout;
}

/** The layout the browser kept for `station` before it moved into the flow file, for a flow whose monitors are
 *  `monitors` (block ids): only when it names at least one of them (the copy mirrored whichever flow was last open, so
 *  another flow's is not this one's), and only the instruments this flow has. It stays in the browser until the flow
 *  that took it is saved (`dropBrowserLayout`). A copy that is not a layout is no one's: removed. */
export function peekBrowserLayout(station: string, monitors: readonly string[]): BoardLayout | undefined {
  if (!station) return undefined;
  const key = browserKey(station);
  let raw: unknown;
  try {
    const text = localStorage.getItem(key);
    if (text === null) return undefined;
    raw = JSON.parse(text);
  } catch {
    return void writeStored(key, undefined); // not even JSON
  }
  const kept = readLayout(raw);
  if (!kept) return void writeStored(key, undefined);
  const mine = new Set(monitors);
  const instruments = (kept.instruments ?? []).filter((i) => mine.has(i.block));
  return instruments.length ? { ...kept, instruments } : undefined;
}

/** The browser's old copy for `station`, gone: the flow that took it is saved. */
export function dropBrowserLayout(station: string) {
  if (station) writeStored(browserKey(station), undefined);
}

/** What a flow opens its Board with. */
export type Opening = {
  layout: BoardLayout | undefined;
  /** The layout is the browser's old copy: the flow has a change to save. */
  fromBrowser: boolean;
  /** The flow's `board` key could not be read: it opens with the automatic layout. */
  unreadable: boolean;
};

/** The layout a flow opens with: its own (`own`, the file's `board` key as it is: unreadable, then the automatic one),
 *  else the browser's old copy for its station when that is this flow's (`monitors`), never into a read-only example. */
export function openingLayout(own: unknown, station: string, monitors: readonly string[], readOnly = false): Opening {
  if (own !== undefined && own !== null) {
    const layout = readLayout(own) ?? undefined;
    return { layout, fromBrowser: false, unreadable: !layout };
  }
  const kept = readOnly ? undefined : peekBrowserLayout(station, monitors);
  return { layout: kept, fromBrowser: !!kept, unreadable: false };
}

/** The Board's layout, held in the project: the flow's own (`custom`), else the station's (`given`). `set` changes the
 *  flow's (undefined: back to the station's); the project takes it from there (unsaved until Save writes the .psf). */
export function useBoardLayout(given: BoardLayout | undefined) {
  const [own, set] = useState<BoardLayout | undefined>();
  return { layout: own ?? given, custom: own, set };
}
