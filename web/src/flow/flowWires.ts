// What the Flow canvas works out about its wires on each change: how many meet at each icon port,
// which dangle from a port its `if` hides, and the routes they take round the blocks.

import type { ReactFlowState } from "@xyflow/react";
import { branchPoints, iconValid, placeIconPorts, routeFromNodeLookup, squareUp } from "@paperboatlab/ui/canvas";
import { isBlock, type FlowNode, type Wire } from "./flowModel.ts";

/** Icon ports: wires per port (3 or more draw a junction dot) and ports hidden by their `if`, whose wires stay as missing. */
export function iconWireCounts(nodes: FlowNode[], edges: Wire[]) {
  const count = new Map<string, Record<string, number>>();
  for (const w of edges)
    for (const [node, handle] of [
      [w.source, w.sourceHandle],
      [w.target, w.targetHandle],
    ] as const) {
      if (!handle) continue;
      const c = count.get(node) ?? {};
      c[handle] = (c[handle] ?? 0) + 1;
      count.set(node, c);
    }
  const dangling = new Set<string>();
  for (const n of nodes) {
    if (!isBlock(n) || !iconValid(n.data.def.view?.icon)) continue;
    for (const p of placeIconPorts(n.data.def.view!.icon!, n.data.params))
      if (p.hidden) dangling.add(`${n.id}:${p.port.id}`);
  }
  return {
    count,
    missing: new Set(
      [...dangling].filter((k) =>
        edges.some((w) => `${w.source}:${w.sourceHandle}` === k || `${w.target}:${w.targetHandle}` === k),
      ),
    ),
  };
}

/** Blocks commented out (not bypassed): their wires are drawn faded. */
export const commentedOutIds = (nodes: FlowNode[]) =>
  new Set(
    nodes
      .filter(isBlock)
      .filter((n) => n.data.commented && n.data.commentMode !== "through")
      .map((n) => n.id),
  );

/**
 * Route every wire shown round the blocks, from where React Flow has measured the nodes and their ports
 * (the kit's routeFromNodeLookup, 190 x 130 for a block not measured yet); then mark where wires out of one
 * port branch off each other, as drawn (along their saved bends, if any).
 */
export function routeCanvasWires(nodeLookup: ReactFlowState["nodeLookup"], shownEdges: Wire[]) {
  const routes = routeFromNodeLookup(
    nodeLookup,
    shownEdges.map((w) => ({
      id: w.id,
      source: w.source,
      sourceHandle: w.sourceHandle,
      target: w.target,
      targetHandle: w.targetHandle,
      step: w.data?.type === "step",
    })),
    { unmeasured: { width: 190, height: 130 } },
  );
  const drawn = shownEdges.flatMap((w) => {
    const r = routes.get(w.id);
    if (!r) return [];
    const points = w.data?.points ? squareUp(r.points[0], w.data.points, r.points[r.points.length - 1]) : r.points;
    return [{ id: w.id, from: `${w.source}:${w.sourceHandle ?? ""}`, points }];
  });
  for (const [id, at] of branchPoints(drawn)) routes.set(id, { ...routes.get(id)!, branches: at });
  return routes;
}

/** What the routing reads of the wires shown: each one's ends, kind and saved bends, as one string. */
const wiresKey = (edges: readonly Wire[]) =>
  edges
    .map(
      (w) =>
        `${w.id}|${w.source}|${w.sourceHandle ?? ""}|${w.target}|${w.targetHandle ?? ""}|${w.data?.type}|${JSON.stringify(w.data?.points ?? "")}`,
    )
    .join(";");

/**
 * Where the parts and their ports are (the kit's nodeGeometry), to whole pixels: React Flow measures a port again after
 * each zoom and fit, and its answer moves in the 4th decimal each time (58.99988, 59.00004, 59.00009), which made every
 * measure a change and every change a new route. The routes are worked out from whole pixels (routeFromNodeLookup).
 */
export const wholePixels = (geometry: string) =>
  geometry.replace(/-?\d+\.\d+(?:e[-+]?\d+)?/g, (n) => String(Math.round(Number(n))));

/** A pass that took longer than this (ms), or a flow with more wires than this, makes the next change wait for the end of the task it came in. */
const SLOW_MS = 24;
const MANY_WIRES = 60;

/**
 * The routes of the wires shown, worked out again only when what they depend on changed: the wires as the routing reads
 * them, or where the parts and their ports are (`geometry`, the kit's nodeGeometry through `wholePixels`, which stands
 * for the node lookup React Flow changes in place). Two things made 200 blocks take minutes to open (#573): the wires
 * shown are a new array on every render, so a memo keyed by the array worked every route out again on each render; and
 * the kit's blocks each have the canvas measure their ports as they mount, so a flow of 200 changed its geometry 200
 * times, one block at a time, in one task. One pass takes long in a big flow (the router's work grows faster than the
 * wires), so after a slow pass the next change waits (`schedule` calls back, once, when to look again): the changes of
 * one task become one pass, and the wires keep their last routes meanwhile. A small flow routes at once.
 * `passes` counts the routes worked out, for a test that counts work, not time.
 */
export function routeCache(
  route: typeof routeCanvasWires = routeCanvasWires,
  schedule: (again: () => void) => void = (again) => void setTimeout(again, 0),
  now: () => number = () => performance.now(),
) {
  let key: string | undefined;
  let routes: ReturnType<typeof routeCanvasWires> | undefined;
  let took = 0;
  let waiting = false;
  let due = false;
  const cache = {
    passes: 0,
    /** `again`: asked to be called when the canvas should ask again, after a change that waited. */
    routes(
      nodeLookup: ReactFlowState["nodeLookup"],
      shownEdges: Wire[],
      geometry: string,
      again: () => void = () => {},
    ) {
      const asked = `${geometry}\n${wiresKey(shownEdges)}`;
      if (routes && asked === key) return routes;
      if (routes && (took > SLOW_MS || shownEdges.length > MANY_WIRES) && !due) {
        if (!waiting) {
          waiting = true;
          schedule(() => {
            waiting = false;
            due = true;
            again();
          });
        }
        return routes;
      }
      due = false;
      key = asked;
      cache.passes++;
      const start = now();
      routes = route(nodeLookup, shownEdges);
      took = now() - start;
      return routes;
    },
  };
  return cache;
}
