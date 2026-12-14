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
