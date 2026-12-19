// What editing the Variables card does to the list, and to the blocks bound to it (Variables.tsx): pure, so it is tested.
import { freeName, refersTo, renameRef } from "@paperboatlab/ui/canvas";
import { isBlock, type FlowNode } from "./flow/flowModel.ts";
import { toGraph } from "./flow/flowGraph.ts";
import { renameBindings, renameDefinitions } from "./flow/variableBindings.ts";
import type { Variable, Variables } from "./protocol.ts";

export { renameRef };

/** Rewrite just the bindings. Keep canvas state, including selections and positions. */
export function renamedIn(nodes: FlowNode[], from: string, to: string): FlowNode[] {
  for (const n of nodes) {
    if (
      !isBlock(n) &&
      n.data.lost &&
      Object.values(n.data.values ?? {}).some((v) => refersTo(v, from) || refersTo(v, to))
    )
      throw new Error(`Locate the linked subsystem "${n.id}" before renaming.`);
  }
  const flow = renameBindings(toGraph(nodes, []), from, to);
  const blocks = new Map(flow.nodes.map((n) => [n.id, n.params]));
  const groups = new Map(flow.groups?.map((g) => [g.id, g.values]));
  return nodes.map((n) => {
    if (isBlock(n)) {
      const params = blocks.get(n.id) ?? n.data.params;
      return params === n.data.params ? n : { ...n, data: { ...n.data, params } };
    }
    const values = groups.get(n.id) ?? n.data.values;
    return values === n.data.values ? n : { ...n, data: { ...n.data, values } };
  });
}

/** A list with one variable changed: a rename also rewrites the formulas that use it. */
export function withVariable(list: Variables, name: string, next: Variable): Variables {
  if (next.name !== name) return renameDefinitions(list, name, next.name);
  return list.map((v) => (v.name === name ? next : v));
}

/** A new number variable, named so no other one has its name. */
export const newVariable = (list: Variables): Variable => ({ name: freeName("x", list), type: "number", value: 0 });

/** Another app's live variables (Julix's session) under the flow's own, as Simulink takes the base workspace under the
 *  model's: a name the flow has is the flow's, so the live one is `shadowed` (greyed in the card, never used). */
export function liveRows(own: Variables, live: Variables): { v: Variable; shadowed: boolean }[] {
  const mine = new Set(own.map((v) => v.name));
  return live.map((v) => ({ v, shadowed: mine.has(v.name) }));
}

/** Julix's variables as the station has them, then those only the page's server has (no station yet, or one Julix
 *  hasn't found): the same list once the page has handed them to its station. */
export function liveOf(station: Variables, page: Variables): Variables {
  const have = new Set(station.map((v) => v.name));
  return [...station, ...page.filter((v) => !have.has(v.name))];
}

/** What a param can be bound to: the flow's variables, then the live ones they don't hide and that carry a value. */
export function bindable(own: Variables, live: Variables): Variables {
  return [
    ...own,
    ...liveRows(own, live)
      .filter(({ v, shadowed }) => !shadowed && v.value !== undefined)
      .map(({ v }) => v),
  ];
}

/** The app a live source names ("julix" → "Julix"). */
export const sourceLabel = (source: string) => (source ? source[0].toUpperCase() + source.slice(1) : "another app");
