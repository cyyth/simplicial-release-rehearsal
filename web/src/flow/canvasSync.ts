// The Flow canvas kept in step with the station: what it loads it with, unless the user changed the canvas
// since this same station did; linked blocks that follow station objects; and wires that lost a block or a port.

import { useEffect, useRef, type Dispatch, type SetStateAction } from "react";
import { useNodesInitialized } from "@xyflow/react";
import type { EngineState } from "../engine.ts";
import { resolveBlocks, syncLinked, withoutLooseWires, type FlowNode, type Wire } from "./flowModel.ts";
import { fromGraph, toGraph } from "./flowGraph.ts";

/** What the canvas was last loaded with: from which station (`engine`), as what (`graph`, as text), after how many
 *  File › Opens (`opened`), and whether that was a flow (`flow`: a graph.load or a file, not the empty canvas before
 *  the station's starter came). */
export type Loaded = { engine: string; graph: string; opened: number; flow: boolean };

/** What the canvas takes when the station loads it (graph.load), a file opens or the catalog changes: the station's
 *  flow (`state.loaded`), unless the canvas is the user's work (`keep`: changed since this same station loaded a flow
 *  on it, and no file opened since). Before the station's starter came, the canvas holds only the linked blocks its
 *  station.load put there, which are no one's work: the starter replaces them. */
export function loadCanvas(
  canvas: Loaded,
  now: { nodes: FlowNode[]; edges: Wire[] },
  state: Pick<EngineState, "loaded" | "opened" | "blocks" | "engine">,
): { keep: true } | { keep: false; nodes: FlowNode[]; edges: Wire[]; canvas: Loaded } {
  const edited =
    canvas.flow &&
    canvas.opened === state.opened &&
    now.nodes.length > 0 &&
    canvas.engine === state.engine &&
    JSON.stringify(toGraph(now.nodes, now.edges)) !== canvas.graph;
  if (edited) return { keep: true };
  const g = state.loaded ? fromGraph(state.loaded, state.blocks) : { nodes: [], edges: [] };
  return {
    keep: false,
    ...g,
    canvas: {
      engine: state.engine,
      graph: JSON.stringify(toGraph(g.nodes, g.edges)),
      opened: state.opened,
      flow: !!state.loaded,
    },
  };
}

export function useCanvasSync(
  state: EngineState,
  nodes: FlowNode[],
  edges: Wire[],
  setNodes: Dispatch<SetStateAction<FlowNode[]>>,
  setEdges: Dispatch<SetStateAction<Wire[]>>,
  fitView: () => void,
  live = false,
) {
  // What the canvas was loaded as, and from which station: a station that comes back (restarted,
  // reconnected) doesn't overwrite what the user changed since.
  const canvas = useRef<Loaded>({ engine: "", graph: "", opened: 0, flow: false });
  const current = useRef({ nodes, edges });
  current.current = { nodes, edges };

  // The view is fitted to what was loaded once its blocks are all measured. A fit asked for any sooner is made
  // with the first block that measures itself (a subsystem's card does at once), and shows that block alone.
  // This comes before the load, so the measurements of the blocks it replaces don't count as the new ones'.
  const measured = useNodesInitialized();
  const unfitted = useRef(false);
  useEffect(() => {
    if (!measured || !unfitted.current) return;
    unfitted.current = false;
    fitView();
  }, [measured, fitView]);

  // Linked blocks follow the station: one per object that spawns one.
  useEffect(() => {
    if (live) return;
    setNodes((ns) => syncLinked(ns, state.station, state.objects, state.blocks));
  }, [live, state.station, state.objects, state.blocks, setNodes]);
  // Wires to a block that's gone (its station object was removed), or to a port it no
  // longer has (a magic block switched form), go too.
  useEffect(() => {
    setEdges((es) => withoutLooseWires(nodes, es));
  }, [nodes, setEdges]);

  // The station decides what the canvas opens with (graph.load), unless the user changed
  // the canvas since this same station loaded it: then the canvas stays, checked against the
  // (perhaps new) catalog, so a block that's gone shows as missing instead of vanishing.
  useEffect(() => {
    if (live) return; // the live document owns the canvas across station reconnects
    const now = current.current;
    const r = loadCanvas(canvas.current, now, {
      loaded: state.loaded,
      opened: state.opened,
      blocks: state.blocks,
      engine: state.engine,
    });
    if (r.keep) {
      setNodes((ns) => resolveBlocks(ns, now.edges, state.blocks));
      return;
    }
    setNodes(r.nodes);
    setEdges(r.edges);
    canvas.current = r.canvas;
    unfitted.current = r.nodes.length > 0; // an empty flow has nothing to fit, and the first block added stays put
  }, [state.loaded, state.opened, state.blocks, state.engine, setNodes, setEdges]);
}
