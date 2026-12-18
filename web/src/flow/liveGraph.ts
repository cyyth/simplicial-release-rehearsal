import { canvas, type Canvas } from "@paperboatlab/collab/canvas";
import type { Adapter } from "@paperboatlab/collab/session";
import { renameBindings, renameDefinitions, renameFormula } from "./variableBindings.ts";
import type { Graph, GraphEdge, GraphNode, Overrides, StationFlow } from "../protocol.ts";

// One step includes the canvas and the definitions its bindings use. Identity is
// independent of array order and React Flow's transient edge IDs. Two
// different ports on the same pair of blocks are different wires.
export type LiveDocument = Pick<StationFlow, "flow" | "variables"> & { variableOverrides?: Overrides["variables"] };
export type Edit = { before: LiveDocument; after: LiveDocument };
export const wireId = (e: GraphEdge) => JSON.stringify([e.from, e.to]);
export const canonical = (x: unknown): string =>
  JSON.stringify(x, (_, v) =>
    v && typeof v === "object" && !Array.isArray(v)
      ? Object.fromEntries(
          Object.keys(v)
            .sort()
            .map((k) => [k, v[k]]),
        )
      : v,
  );

export const same = (a: unknown, b: unknown) => a === b || canonical(a) === canonical(b);

function conflict(): never {
  throw new Error("Another edit changed the same block, wire or variable.");
}

/** Use the shared canvas to validate the topology. A linked subsystem
 * stores its children in the .pss, so model its boundary as one vertex. */
export function topology(g: Graph): Canvas {
  const links = new Set(g.groups?.filter((x) => x.source).map((x) => x.id));
  const owner = (id: string) => {
    const prefix = id.split("/")[0];
    return links.has(prefix) ? prefix : id;
  };
  return canvas.read(
    JSON.stringify({
      nodes: [...g.nodes, ...(g.groups ?? [])].map((n) => ({
        id: n.id,
        name: n.id,
        x: n.pos?.[0] ?? 0,
        y: n.pos?.[1] ?? 0,
      })),
      edges: g.edges.map((e) => ({ id: wireId(e), from: owner(e.from[0]), to: owner(e.to[0]) })),
    }),
  );
}

// Apply only fields touched by the gesture. Keep absent defaults absent
// and retain any properties the editor doesn't display.
function fields<T extends object>(before: T, after: T, onto: T, strict: boolean): T {
  const out = { ...onto };
  for (const key of new Set([...Object.keys(before), ...Object.keys(after)]) as Set<keyof T>) {
    if (same(before[key], after[key])) continue;
    if (strict && !same(onto[key], before[key])) conflict();
    if (Object.hasOwn(after, key))
      Object.defineProperty(out, key, { value: after[key], writable: true, enumerable: true, configurable: true });
    else delete out[key];
  }
  return out;
}

function nodeFields(prev: GraphNode, change: GraphNode, current: GraphNode, strict: boolean): GraphNode {
  const { params: p, ...from } = prev;
  const { params: q, ...to } = change;
  const node = fields<GraphNode>(from, to, current, strict);
  if (!same(p, q)) {
    const params = fields(p ?? {}, q ?? {}, current.params ?? {}, strict);
    if (Object.keys(params).length || q) node.params = params;
    else delete node.params;
  }
  return node;
}

function patch<T extends GraphNode | GraphEdge>(
  before: T[],
  after: T[],
  onto: T[],
  id: (v: T) => string,
  strict: boolean,
) {
  const index = (list: T[]) => new Map(list.map((v) => [id(v), v]));
  const next = index(onto),
    a = index(before),
    b = index(after);
  for (const [key, prev] of a) {
    const change = b.get(key);
    if (same(prev, change)) continue;
    const current = next.get(key);
    if (!current) conflict();
    if (!change) {
      if (strict && !same(current, prev)) conflict();
      next.delete(key);
    } else if ("id" in prev && "id" in change && "id" in current) {
      next.set(key, nodeFields(prev, change, current, strict) as T);
    } else next.set(key, fields(prev, change, current, strict));
  }
  for (const [key, added] of b) {
    if (a.has(key)) continue;
    if (next.has(key)) conflict();
    next.set(key, added);
  }
  return [...next.values()];
}

/** Strict when rebasing an unconfirmed step or undo. For the editor ↔ file
 * conversion the two representations can have different implicit defaults. */
export function applyGraphEdit({ before, after }: { before: Graph; after: Graph }, onto: Graph, strict = true): Graph {
  if (!same(before.groups, after.groups)) throw new Error("Save a copy to change subsystem structure.");
  const nodes = patch(before.nodes, after.nodes, onto.nodes, (n) => n.id, strict);
  let edges = patch(before.edges, after.edges, onto.edges, wireId, strict);
  const kept = new Set(nodes.map((n) => n.id));
  let model = topology(onto);
  for (const n of onto.nodes) {
    if (kept.has(n.id)) continue;
    model = canvas.apply(model, { op: { kind: "remove", id: n.id } }, "peer");
  }
  const gone = new Set(onto.edges.filter((e) => !model.edges.has(wireId(e))).map(wireId));
  // A local delete removes incident wires in the same step. An inverse
  // or stale delete must never silently remove a new wire from a peer.
  if (strict && edges.some((e) => gone.has(wireId(e)))) conflict();
  edges = edges.filter((e) => !gone.has(wireId(e)));
  const result = { ...onto, nodes, edges };
  topology(result);
  return result;
}

// A snapshot can span several accepted renames. Overlay the changed instance
// values by ID onto the expanded canvas, keeping linked children and defaults.
export function expandGraph(before: Graph, after: Graph, initial: Graph): Graph {
  const shape = (g: Graph) => g.groups?.map(({ values: _values, ...group }) => group);
  if (!same(shape(before), shape(after)) || before.flow !== after.flow)
    throw new Error("The subsystem structure changed. Open the file again.");
  const graph = applyGraphEdit({ before, after: { ...after, groups: before.groups } }, initial, false);
  const changes = new Map(
    after.groups?.filter((g, i) => !same(g.values, before.groups?.[i].values)).map((g) => [g.id, g.values]),
  );
  if (!changes.size) return graph;
  return { ...graph, groups: graph.groups?.map((g) => (changes.has(g.id) ? { ...g, values: changes.get(g.id) } : g)) };
}

function removed(before: LiveDocument, after: LiveDocument) {
  const kept = new Set(after.variables?.map((v) => v.name));
  return (before.variables ?? []).map((v) => v.name).filter((name) => !kept.has(name));
}

function renamed(doc: LiveDocument, from: string, to?: string, linked?: Graph["groups"]): LiveDocument {
  const variableOverrides =
    doc.variableOverrides &&
    Object.fromEntries(
      Object.entries(doc.variableOverrides).map(([k, v]) => [
        k,
        v && typeof v === "object" && typeof v.expr === "string" ? { ...v, expr: renameFormula(v.expr, from, to) } : v,
      ]),
    );
  return {
    ...doc,
    flow: renameBindings(doc.flow, from, to, linked),
    variables: doc.variables && renameDefinitions(doc.variables, from, to),
    ...(variableOverrides && { variableOverrides }),
  };
}

// A rename is one gesture. Derive its complete result independently of what
// was submitted, including local bindings that must stay exactly as they were.
function checkBindings(before: LiveDocument, after: LiveDocument, linked?: Graph["groups"]) {
  const gone = removed(before, after);
  const added = removed(after, before);
  if (gone.length && added.length) {
    const [from] = gone,
      [to] = added;
    if (gone.length !== 1 || added.length !== 1 || !same(renamed(before, from, to, linked), after))
      throw new Error("The rename conflicts with another change. Check the variable and its bindings.");
    return { from, to };
  }
  if (!same(before.flow.groups, after.flow.groups)) throw new Error("Save a copy to change subsystem structure.");
  for (const name of gone) renamed(after, name, undefined, linked);
}

// Keep the original file's implicit defaults and extensions for an ordinary
// rename too. Other project edits continue through the normal Save path.
export function ordinaryRename(original: StationFlow, baseline: StationFlow, next: StationFlow) {
  const gone = removed(baseline, next),
    added = removed(next, baseline);
  if (gone.length !== 1 || added.length !== 1) return next;
  const rename = (file: StationFlow) => {
    const { flow, variables, overrides } = file;
    const result = renamed(
      { flow, variables, variableOverrides: overrides?.variables },
      gone[0],
      added[0],
      baseline.flow.groups,
    );
    return {
      ...file,
      flow: result.flow,
      variables: result.variables,
      ...(result.variableOverrides && { overrides: { ...overrides, variables: result.variableOverrides } }),
    };
  };
  if (same(rename(baseline), { ...next, station: baseline.station })) return rename(original);
  // A separate canvas edit (including a canvas-only undo) must not put
  // a removed name back into the file alongside the new definition.
  renamed({ ...next, variableOverrides: next.overrides?.variables }, gone[0]);
  return next;
}

export function applyEdit(
  { before, after }: Edit,
  onto: LiveDocument,
  strict = true,
  linked?: Graph["groups"],
): LiveDocument {
  const rename = checkBindings(before, after, linked);
  if (rename && !strict) return renamed(onto, rename.from, rename.to, linked);
  const { flow: from, variableOverrides: prev, ...oldDefinitions } = before;
  const { flow: to, variableOverrides: next, ...definitions } = after;
  const result: LiveDocument = {
    // Flow variables have names but no stable IDs across a rename. Keep
    // their ordered list together, including dependent formulas.
    ...fields(oldDefinitions, definitions, onto, strict),
    flow: applyGraphEdit({ before: from, after: { ...to, groups: from.groups } }, onto.flow, strict),
  };
  if (!same(from.groups, to.groups)) {
    if (!same(from.groups, onto.flow.groups)) conflict();
    result.flow.groups = to.groups;
  }
  if (!same(prev, next)) {
    // Keep overrides the current station doesn't expose to the editor.
    const overrides = fields(prev ?? {}, next ?? {}, onto.variableOverrides ?? {}, strict);
    if (Object.keys(overrides).length || next) result.variableOverrides = overrides;
    else delete result.variableOverrides;
  }
  if (strict) {
    // On rebase and undo, the projected edit must still be a complete
    // rename. A peer may have introduced a use that we don't own.
    checkBindings(onto, result, linked);
    // A pending binding can also reintroduce a name a peer removed.
    for (const name of removed(before, result)) renamed(result, name, undefined, linked);
  }
  return result;
}

export function flowAdapter(
  check: (g: Graph) => void,
  reject: (error: unknown) => void,
  linked?: Graph["groups"],
): Adapter<LiveDocument, Edit> {
  const guarded = <T>(fn: () => T): T => {
    try {
      return fn();
    } catch (error) {
      reject(error);
      throw error;
    }
  };
  return {
    read: (text) => JSON.parse(text) as LiveDocument,
    write: canonical,
    encode: (edit) => edit,
    decode: (edit) => edit as Edit,
    apply: (g, edit) =>
      guarded(() => {
        if (!same(g, edit.before)) conflict();
        checkBindings(g, edit.after, linked);
        check(edit.after.flow);
        return edit.after;
      }),
    rebase: (local, peer) =>
      guarded(() => {
        const merged = applyEdit(local, peer.after, true, linked);
        checkBindings(local.after, merged, linked);
        check(merged.flow);
        return [
          { before: peer.after, after: merged },
          { before: local.after, after: merged },
        ];
      }),
  };
}

/** A local inverse is conditional on the fields it edits. Once a peer takes
 * one of them the inverse is gone, even if a later edit restores its value. */
export class FlowHistory {
  past: Edit[] = [];
  future: Edit[] = [];
  private current?: LiveDocument;
  private readonly check: (g: Graph) => void;
  private readonly linked?: Graph["groups"];

  constructor(check: (g: Graph) => void, linked?: Graph["groups"]) {
    this.linked = linked;
    this.check = check;
  }

  private inverse(edit: Edit, onto: LiveDocument) {
    const after = applyEdit(edit, onto, true, this.linked);
    this.check(after.flow);
    return after;
  }

  add(edit: Edit) {
    this.current = edit.after;
    this.past = [...this.past.slice(-99), { before: edit.after, after: edit.before }];
    this.future = [];
  }
  peer(graph: LiveDocument) {
    const previous = this.current;
    this.current = graph;
    if (!previous) return;
    // Walk both sides of this peer step in parallel. An inverse must fit
    // both, even when a newer inverse was dropped. Otherwise a move back
    // to an older position could revive that move or even a block removal.
    const safe = (stack: Edit[]) => {
      let prior = previous;
      let at = graph;
      const kept: Edit[] = [];
      for (const item of stack.toReversed()) {
        try {
          const before = this.inverse(item, prior);
          at = this.inverse(item, at);
          prior = before;
          kept.unshift(item);
        } catch {
          // A conflicting inverse can't be used again.
        }
      }
      return kept;
    };
    this.past = safe(this.past);
    this.future = safe(this.future);
  }
  step(current: LiveDocument, redo: boolean): Edit | null {
    const stack = redo ? this.future : this.past;
    for (let item = stack.pop(); item; item = stack.pop()) {
      let after: LiveDocument;
      try {
        after = this.inverse(item, current);
      } catch {
        // A port or binding can also become unavailable before reconciliation.
        continue;
      }
      this.current = after;
      (redo ? this.past : this.future).push({ before: after, after: current });
      return { before: current, after };
    }
    return null;
  }
}
