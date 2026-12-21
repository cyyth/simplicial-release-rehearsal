// Ctrl K's items (the kit's Search): the registry's commands, the catalog's blocks, the stations that answer and the
// flow's variables; quick add at a point lists the blocks alone. Pure; web/test/searchItems.test.ts runs it.
import {
  type Command,
  EXAMPLES_TO_INSTALL,
  EXAMPLES_TO_INSTALL_LABEL,
  formatNumber,
  isEnabled,
  type SearchItem,
} from "@paperboatlab/ui";
import { MENUS, PAGES, type Page } from "./menus.ts";
import type { BlockDef, Variables } from "./protocol.ts";
import type { Found } from "./stations.ts";

const fmt = (v: unknown) => (typeof v === "number" ? formatNumber(v) : String(v));

/** The catalog's blocks a person can add (not a station object's), by toolkit. */
export const addableBlocks = (blocks: BlockDef[]) =>
  blocks.filter((b) => !b.linked).sort((a, b) => (a.group ?? "").localeCompare(b.group ?? ""));

/** The blocks as Search items; `place` adds one (quick add places it at its point). */
export const blockItems = (blocks: BlockDef[], place: (b: BlockDef) => void): SearchItem[] =>
  blocks.map((b) => ({
    id: `b:${b.type}`,
    label: b.label,
    detail: `${b.kind} · ${b.group ?? b.type}`,
    group: b.group ?? "Blocks",
    scope: "Blocks",
    icon: b.kind === "monitor" ? "a-board" : "a-flow",
    run: () => place(b),
  }));

/** Everything Ctrl K lists, in its order: commands (what can't run last), blocks, stations, variables. */
export function searchItems(o: {
  commands: Command[];
  blocks: SearchItem[];
  stations: Found[];
  /** The station the page is on now. */
  url: string;
  openStation: (station: Found) => void;
  variables: Variables;
  varValues: Record<string, unknown>;
  showVariables: () => void;
}): SearchItem[] {
  return [
    ...o.commands
      .filter((c) => !c.quiet)
      .sort((a, b) => Number(!isEnabled(a)) - Number(!isEnabled(b)))
      .map(
        (c): SearchItem => ({
          // what can't run goes last
          id: c.id,
          label: c.label,
          group: c.group === EXAMPLES_TO_INSTALL ? EXAMPLES_TO_INSTALL_LABEL : "Commands",
          scope: "Commands",
          icon: c.id.startsWith("view.") && PAGES.includes(c.id.slice(5) as Page) ? "go" : "command",
          detail: c.id.startsWith("example:") ? c.meta : MENUS.find((m) => m.id === c.menu)?.label,
          shortcut: c.shortcut,
          disabled: !isEnabled(c),
          why: c.why,
          run: c.run,
        }),
      ),
    ...o.blocks.map((b) => ({ ...b, group: "Blocks" })),
    ...o.stations.map(
      (f): SearchItem => ({
        id: `s:${f.url ?? `package:${f.path}`}`,
        label: `Station: ${f.name}${!f.url && f.version ? ` ${f.version}` : ""}`,
        group: "Stations",
        scope: "Stations",
        icon: "go",
        detail:
          f.url === o.url
            ? `${f.path ? `${f.path}${f.version ? ` · ${f.version}` : ""}` : f.url} · open now`
            : [f.path, f.path && f.version, f.path ? undefined : f.url].filter(Boolean).join(" · "),
        disabled: !!f.url && f.url === o.url,
        why: "The page is on this station",
        run: () => o.openStation(f),
      }),
    ),
    ...o.variables.map(
      (v): SearchItem => ({
        id: `v:${v.name}`,
        label: v.name,
        group: "Variables",
        scope: "Variables",
        icon: "a-variables",
        detail: [v.expr ? `ƒ ${v.expr}` : fmt(v.value ?? o.varValues[v.name] ?? ""), v.unit, v.group]
          .filter(Boolean)
          .join(" · "),
        run: o.showVariables,
      }),
    ),
  ];
}
