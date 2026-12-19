// The window's bar: the lockup, then, once the splash has handed over, the menus (menus.ts), the workspace well, the
// view mode, the Console key, Notifications and the Panels key; the window keys at its end.
import {
  AppMark,
  describe,
  Icon,
  MenuBar,
  Notifications,
  PanelsKey,
  Segmented,
  WindowKeys,
  useBarFit,
  type Command,
  type usePanelFit,
  type useToasts,
} from "@paperboatlab/ui";
import type { ReactNode, RefObject } from "react";
import { MENUS, PANES, type Mode } from "./menus.ts";
import { MODE_KEYS, PANE_NAME, sketch } from "./windowLayout.ts";

/** A view mode's name, and its picture (its window sketch) for the view switch folded in a narrow bar (the kit's
 *  useBarFit shows one or the other, the name then kept for a screen reader). */
const modeLabel = (m: Mode, name: string) => (
  <>
    <svg className="mode-pic bar-icon" viewBox="0 0 64 44" width="23" height="16" aria-hidden="true">
      {Object.values(sketch(m, true)).map(([x, y, w, h], i) => (
        <rect key={i} x={x} y={y} width={w} height={h} rx="3" />
      ))}
    </svg>
    <span className="bar-label">{name}</span>
  </>
);

/** `booted`: the splash has handed over; `commands`: the registry's, for the menus; `well`: the workspace well, if a
 *  folder or hub is open; `mode`, `onMode`: the view mode; `station`: the Station page is shown; `fit`: the panels as
 *  laid out (the Panels key); `console`, `onConsole`, `errors`, `conKey`: the Console key, its badge, and the key itself
 *  (the Console window goes back to it); `notes`: the toasts Notifications keeps. */
export function Bar({
  booted,
  commands,
  well,
  people,
  mode,
  onMode,
  station,
  fit,
  console: consoleOpen,
  onConsole,
  errors,
  conKey,
  notes,
}: {
  booted: boolean;
  commands: Command[];
  well: ReactNode;
  people?: ReactNode;
  mode: Mode;
  onMode: (m: Mode) => void;
  station: boolean;
  fit: Pick<ReturnType<typeof usePanelFit>, "toggle" | "shown">;
  console: boolean;
  onConsole: () => void;
  errors: number;
  conKey: RefObject<HTMLButtonElement | null>;
  notes: ReturnType<typeof useToasts>;
}) {
  /** A bar out of room (#52), folded by the kit (useBarFit, the owner's choice 2026-12-08): first the workspace well
   *  shrinks (its barFold), then the view switch shows its pictures (data-bar-fold 2), then the kit's icons only: the
   *  menus one Menu key, the keys their icons; at the last the wordmark goes. 560 px is the least width (the owner,
   *  2026-12-08; a Paperboat window is never narrower than 960 px, so this matters only in a browser tab). */
  const bar = useBarFit({ least: 560 });
  return (
    <header ref={bar} className="bar">
      <span className="lk">
        <AppMark app="simplicial" size={26} idle paused={!booted} label="Simplicial" />
        <span className="wm">Simplicial</span>
      </span>
      {booted && (
        <>
          <MenuBar commands={commands} menus={MENUS} groupTitles={{ theme: "Theme" }} />
          {well}
          <span className="bend">
            <span className="modes" title="View mode (Alt M steps through them)" data-bar-fold="2">
              <Segmented
                label="View mode"
                value={mode}
                onChange={onMode}
                options={MODE_KEYS.map(([value, name, hint]) => ({ value, label: modeLabel(value, name), hint }))}
              />
            </span>
            {people}
            <button
              ref={conKey}
              type="button"
              className="key round bar-key"
              aria-label={`Console (${describe("Ctrl `")})`}
              title={`Console (${describe("Ctrl `")})`}
              aria-pressed={consoleOpen}
              onClick={onConsole}
            >
              <Icon name="a-console" />
              {errors > 0 && <b className="badge bad">{errors}</b>}
            </button>
            <Notifications {...notes} />
            <PanelsKey
              layout={sketch(mode, station)}
              onToggle={fit.toggle}
              panels={PANES[mode]
                .filter((p) => station || p !== "st")
                .map((p) => ({ id: p, label: PANE_NAME[p][0], keys: PANE_NAME[p][1], shown: fit.shown(p) }))}
            />
            <span className="lsep" />
            <WindowKeys />
          </span>
        </>
      )}
      {!booted && (
        <span className="bend">
          <WindowKeys />
        </span>
      )}
    </header>
  );
}
