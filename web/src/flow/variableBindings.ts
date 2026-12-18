import { refersTo, renameInFormula, renameRef } from "@paperboatlab/ui/canvas";
import type { Graph, GraphGroup, ParamValue, Variables } from "../protocol.ts";

// Match resolveMasks: a block starts in its own group. An instance value
// can use the other parameters of that mask, then the enclosing groups.
// Its own name refers outwards (gain = gain is a useful binding).
function scopes(groups: GraphGroup[], linked?: GraphGroup[]) {
  // A .psf keeps linked instances collapsed. Only consult the loaded
  // .pss for lookup, never copy its mask or children into the file.
  const masks = new Map(linked?.filter((g) => g.source).map((g) => [g.id, g.mask]));
  const byId = new Map(groups.map((g) => [g.id, g.source && masks.has(g.id) ? { ...g, mask: masks.get(g.id) } : g]));
  const owner = new Map<string, string>();
  for (const g of groups) {
    for (const id of g.nodes) {
      if (owner.has(id)) throw new Error(`Check the group containing "${id}" before renaming.`);
      owner.set(id, g.id);
    }
  }
  function local(id: string | undefined, name: string, except?: string) {
    for (let depth = 0; id; depth++) {
      const g = byId.get(id);
      if (!g || depth >= 64) throw new Error("Check the subsystem hierarchy before renaming.");
      if (
        name !== except &&
        g.mask?.some(
          (m) => m.name === name && (g.values?.[name] !== undefined || m.expr !== undefined || m.value !== undefined),
        )
      )
        return true;
      except = undefined;
      id = g.parent;
    }
    return false;
  }
  return { owner, local };
}

export function renameFormula(expr: string, from: string, to?: string) {
  if (to && refersTo({ expr }, to)) throw new Error(`A formula already uses "${to}". Choose another name.`);
  if (to) return renameInFormula(expr, from, to);
  if (refersTo({ expr }, from)) throw new Error(`A formula still uses "${from}". Change it first.`);
  return expr;
}

export function renameDefinitions(list: Variables, from: string, to?: string): Variables {
  return list.map((v) => ({
    ...v,
    name: v.name === from && to ? to : v.name,
    ...(v.expr !== undefined ? { expr: renameFormula(v.expr, from, to) } : {}),
  }));
}

/** With no replacement, check that a removed variable has no remaining uses.
 * Mask declarations and defaults are part of the subsystem definition. */
export function renameBindings(flow: Graph, from: string, to?: string, linked?: GraphGroup[]): Graph {
  const { owner, local } = scopes(flow.groups ?? [], linked);
  const binding = (value: ParamValue, id?: string, key?: string): ParamValue => {
    if (to && refersTo(value, to) && !local(id, to, key))
      throw new Error(`The flow already uses "${to}". Choose another name.`);
    if (!refersTo(value, from) || local(id, from, key)) return value;
    if (!to) throw new Error(`The flow still uses "${from}". Change its bindings first.`);
    if (local(id, to, key)) throw new Error(`"${to}" would use a local parameter in "${id}". Choose another name.`);
    return renameRef(value, from, to);
  };
  const map = (params: Record<string, ParamValue>, id?: string, instance = false) => {
    let result = params;
    for (const [k, v] of Object.entries(params)) {
      const next = binding(v, id, instance ? k : undefined);
      if (next === v) continue;
      if (result === params) result = { ...params };
      result[k] = next;
    }
    return result;
  };
  return {
    ...flow,
    nodes: flow.nodes.map((n) => (n.params ? { ...n, params: map(n.params, owner.get(n.id)) } : n)),
    groups: flow.groups?.map((g) => {
      for (const m of g.mask ?? []) {
        if (m.expr === undefined || g.values?.[m.name] !== undefined) continue;
        const value = { expr: m.expr };
        if (binding(value, g.id, m.name) !== value)
          throw new Error(`The mask in "${g.id}" uses "${from}". Update its default first.`);
      }
      return g.values ? { ...g, values: map(g.values, g.id, true) } : g;
    }),
  };
}
