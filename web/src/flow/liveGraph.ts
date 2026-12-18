import { canvas, type Canvas } from "@paperboatlab/collab/canvas";
import type { Adapter } from "@paperboatlab/collab/session";
import { refersTo } from "@paperboatlab/ui/canvas";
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

// A peer may have introduced a *new* use of a name since a rename, or
// renamed a variable a pending block edit now binds. Check both directions.
function checkBindings(before: LiveDocument, after: LiveDocument) {
  const kept = new Set(after.variables?.map((v) => v.name));
  for (const { name } of before.variables ?? []) {
    if (kept.has(name)) continue;
    const uses = (value: unknown) => refersTo(value, name);
    if (
      after.flow.nodes.some((n) => Object.values(n.params ?? {}).some(uses)) ||
      after.variables?.some((v) => v.expr && uses(v)) ||
      Object.values(after.variableOverrides ?? {}).some(
        (v) => v && typeof v === "object" && typeof v.expr === "string" && uses(v),
      )
    )
      throw new Error(`The flow still uses variable "${name}".`);
  }
}

export function applyEdit({ before, after }: Edit, onto: LiveDocument, strict = true): LiveDocument {
  const { flow: from, variableOverrides: prev, ...oldDefinitions } = before;
  const { flow: to, variableOverrides: next, ...definitions } = after;
  const result: LiveDocument = {
    // Flow variables have names but no stable IDs across a rename. Keep
    // their ordered list together, including dependent formulas.
    ...fields(oldDefinitions, definitions, onto, strict),
    flow: applyGraphEdit({ before: from, after: to }, onto.flow, strict),
  };
  if (!same(prev, next)) {
    // Keep overrides the current station doesn't expose to the editor.
    const overrides = fields(prev ?? {}, next ?? {}, onto.variableOverrides ?? {}, strict);
    if (Object.keys(overrides).length || next) result.variableOverrides = overrides;
    else delete result.variableOverrides;
  }
  if (strict) {
    checkBindings(onto, result);
    checkBindings(before, result);
  }
  return result;
}

export function flowAdapter(check: (g: Graph) => void, reject: (error: unknown) => void): Adapter<LiveDocument, Edit> {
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
        checkBindings(g, edit.after);
        check(edit.after.flow);
        return edit.after;
      }),
    rebase: (local, peer) =>
      guarded(() => {
        const merged = applyEdit(local, peer.after);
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

  constructor(check: (g: Graph) => void) {
    this.check = check;
  }

  private inverse(edit: Edit, onto: LiveDocument) {
    const after = applyEdit(edit, onto);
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
