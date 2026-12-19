import { isRef, parseInputs, refersTo, renameInFormula, renameRef } from "@paperboatlab/ui/canvas";
import { resolveMasks } from "./pss.ts";
import type { Graph, GraphGroup, ParamValue, StationFlow, Variables } from "../protocol.ts";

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
      if (owner.has(id)) throw new Error(`Check the group containing "${id}".`);
      owner.set(id, g.id);
    }
  }
  function local(id: string | undefined, name: string, except?: string) {
    for (let depth = 0; id; depth++) {
      const g = byId.get(id);
      if (!g || depth >= 64) throw new Error("Check the subsystem hierarchy.");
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
  return { owner, local, byId };
}

// Sibling assignments can feed back into one another. Only the names
// left on blocks after the same ordered substitutions as Run are global.
// Use the current instance values with the read-only, expanded .pss children.
function resolved(flow: Graph, expanded?: Graph) {
  if (!expanded || !flow.groups?.some((g) => g.source)) return resolveMasks(flow).nodes;
  const links = new Map(flow.groups.filter((g) => g.source).map((g) => [g.id, g]));
  const child = (id: string) => id.includes("/") && links.has(id.split("/")[0]);
  return resolveMasks({
    ...flow,
    nodes: [...flow.nodes, ...expanded.nodes.filter((n) => child(n.id))],
    groups: [
      ...flow.groups.filter((g) => !g.source),
      ...(expanded.groups ?? [])
        .filter((g) => links.has(g.id) || child(g.id))
        .map((g) => {
          const instance = links.get(g.id);
          return instance ? { ...g, values: instance.values, parent: instance.parent } : g;
        }),
    ],
  }).nodes;
}

// A restored document (including older autosaves) has no list of retired
// names. Check the actual references, using the same scopes as a rename.
export function checkSaveBindings(file: StationFlow, external: Variables = [], expanded?: Graph) {
  const globals = new Set([...external, ...(file.variables ?? [])].map((v) => v.name));
  const { owner, local, byId } = scopes(file.flow.groups ?? [], expanded?.groups);
  function check(value: unknown, where: string, group?: string, except?: string) {
    if (!isRef(value)) return;
    for (const name of "var" in value ? [value.var] : parseInputs(value.expr)) {
      if (!globals.has(name) && !local(group, name, except))
        throw new Error(`${where} still uses "${name}". Define it or change the reference first.`);
    }
  }
  for (const v of file.variables ?? []) if (v.expr !== undefined) check({ expr: v.expr }, v.name);
  for (const [name, value] of Object.entries(file.overrides?.variables ?? {})) check(value, name);
  for (const [id, object] of Object.entries(file.overrides?.objects ?? {}))
    for (const [key, value] of Object.entries(object.props ?? {})) check(value, `${id}.${key}`);
  for (const object of file.overrides?.added ?? [])
    for (const [key, value] of Object.entries(object.props ?? {})) check(value, `${object.id}.${key}`);
  for (const n of file.flow.nodes)
    for (const [key, value] of Object.entries(n.params ?? {})) check(value, `${n.id}.${key}`, owner.get(n.id));
  for (const g of byId.values()) {
    for (const [key, value] of Object.entries(g.values ?? {})) check(value, `${g.id}.${key}`, g.id, key);
    for (const m of g.mask ?? []) {
      if (m.expr !== undefined && g.values?.[m.name] === undefined)
        check({ expr: m.expr }, `${g.id}.${m.name}`, g.id, m.name);
    }
  }
  // Report a bad instance assignment at its editable field first.
  for (const n of resolved(file.flow, expanded))
    for (const [key, value] of Object.entries(n.params ?? {})) check(value, `${n.id}.${key}`);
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
export function renameBindings(flow: Graph, from: string, to?: string, expanded?: Graph): Graph {
  const { owner, local } = scopes(flow.groups ?? [], expanded?.groups);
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
  const result = {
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
  for (const n of resolved(result, expanded))
    for (const [key, value] of Object.entries(n.params ?? {}))
      if (refersTo(value, from))
        throw new Error(`${n.id}.${key} still uses "${from}". Change the subsystem bindings first.`);
  return result;
}
