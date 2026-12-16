// The window's geometry: what the panel fit needs to fold the side panels in a narrow window, the window's sketch per
// view mode (the Panels key's previews, the view switch's pictures), and the modes' and panels' names. Pure.
import type { PaneRect } from "@paperboatlab/ui";
import type { Mode, Pane } from "./menus.ts";

// The pages keep 360 px (the flow in Navigator, Station and Flow in Commander, the Board in Lookout): in a narrower
// window the side panels fold to their slim bars (the kit's usePanelFit), the one opened last kept longest. Their
// open widths (Variables.tsx; Lookout's drawers, app.css --stw and --flw), and what else the row takes: the bay's edges
// and padding (2 + 2 × 14), Lookout's gaps between its drawers and the Board, and the page rail at the left (the kit's
// `rail`: 52, stepping aside to a gutter in Commander and Lookout; below the kit's RAIL_BREAK a bar under the pages)
export const PAGES_MIN = 360,
  VARS_W = 312,
  LOOK_W: Partial<Record<Pane, number>> = { st: 380, fl: 480 };
/** The side panels' open widths when the user sized them (the kit's Panel `onWidth`, usePanelWidth); else the defaults above. */
export type PanelWidths = Partial<Record<"st" | "fl" | "r", number>>;
export const GUTTER = 14;
export const rowFixed = (mode: Mode, station: boolean) =>
  2 + 2 * GUTTER + (mode === "lookout" ? (station ? 2 : 1) * GUTTER : 0);

/** The window's row for the kit's usePanelFit, in a view mode: its side panels' open widths (Lookout's drawers, the
 *  Station's only with a station; the Variables; `widths` where the user sized them), the least the pages keep, the rest
 *  of the row, and the rail. */
export const rowOf = (mode: Mode, station: boolean, widths: PanelWidths = {}) => ({
  panels: {
    ...(mode === "lookout"
      ? Object.fromEntries(
          Object.entries({ ...LOOK_W, ...widths }).filter(
            ([p]) => (station || p !== "st") && (p === "st" || p === "fl"),
          ),
        )
      : {}),
    r: widths.r ?? VARS_W,
  },
  main: PAGES_MIN,
  fixed: rowFixed(mode, station),
  rail: mode === "navigator" ? 52 : GUTTER,
});

/** The window's sketch for the Panels key's previews (64 × 44), per mode; without a station, its area goes. */
export function sketch(mode: Mode, station: boolean): Record<string, PaneRect> {
  const s: Record<Mode, Record<string, PaneRect>> = {
    navigator: { n: [4, 4, 6, 36], p: [12, 4, 34, 36], r: [48, 4, 12, 36] },
    commander: { st: [4, 4, 18, 22], fl: [24, 4, 22, 22], bd: [4, 28, 42, 12], r: [48, 4, 12, 36] },
    lookout: { st: [4, 4, 11, 36], bd: [17, 4, 22, 36], fl: [41, 4, 10, 36], r: [53, 4, 7, 36] },
  };
  const out = { ...s[mode] };
  if (!station) {
    delete out.st;
    if (mode === "commander") out.fl = [4, 4, 42, 22];
    if (mode === "lookout") out.bd = [4, 4, 35, 36];
  }
  return out;
}
export const MODE_KEYS: [Mode, string, string][] = [
  ["navigator", "Navigator", "One page at a time"],
  ["commander", "Commander", "Station and Flow side by side, the Board under them"],
  ["lookout", "Lookout", "The Board fills the window; Station and Flow at its sides"],
];
export const PANE_NAME: Record<Pane, [string, string?]> = {
  r: ["Variables", "Ctrl Alt B"],
  st: ["Station"],
  fl: ["Flow"],
  bd: ["Board", "Ctrl J"],
};
