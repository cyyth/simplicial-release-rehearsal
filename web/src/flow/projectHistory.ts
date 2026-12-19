import { commandKey, dialogOpen } from "@paperboatlab/ui";
import { useLayoutEffect, useRef, useState } from "react";
import type { Graph, Variables } from "../protocol.ts";
import type { FlowNode, Wire } from "./flowModel.ts";
import { ordinaryGraph, type GraphSource } from "./liveGraph.ts";
import { collapseLinks } from "./pssLinks.ts";

type View = { nodes: FlowNode[]; edges: Wire[]; variables: Variables };
type Snapshot = View & { key: string; source: GraphSource };
type History = { canUndo: boolean; canRedo: boolean; undo: () => void; redo: () => void };

export type HistoryOptions = {
  view: View;
  restore: (view: View) => void;
  locked: boolean;
  live: History | null;
};

// Canvas-only snapshots can resurrect bindings without their definitions.
// Take the two together, once per edit (a drag ends on pointer up). Save
// doesn't start a new history. Opening a document or joining live does.
export function useProjectHistory(
  { view, restore, locked, live }: HistoryOptions,
  flow: Graph,
  original: Graph | undefined,
  ready: boolean,
): History & { source?: GraphSource } {
  const past = useRef<Snapshot[]>([]);
  const future = useRef<Snapshot[]>([]);
  const current = useRef<Snapshot | null>(null);
  const [, refresh] = useState(0);
  const { nodes, edges, variables } = view;
  const local = ready && !live;
  const source = local ? current.current?.source : undefined;
  useLayoutEffect(() => {
    if (!local) {
      past.current = [];
      future.current = [];
      current.current = null;
      return;
    }
    if (nodes.some((n) => n.dragging)) return;
    // Positions, bindings and wire bends count. Measurements and selection don't.
    const key = JSON.stringify([flow, variables]);
    if (key === current.current?.key) return;
    // Keep extensions and original order with their gesture. A deletion
    // drops the record here, so a later reuse of the ID starts fresh.
    const graph = collapseLinks(flow);
    let next = { view: graph, file: original ?? graph };
    if (source) {
      try {
        next = { view: graph, file: ordinaryGraph(source, graph) };
      } catch {
        // Keep the last usable source. Save will report a projection error.
        next = source;
      }
    }
    if (current.current) {
      past.current = [...past.current.slice(-199), current.current];
      future.current = [];
      refresh((n) => n + 1);
    }
    current.current = {
      key,
      source: next,
      variables,
      nodes: nodes.map(({ selected: _s, dragging: _d, measured: _m, ...n }) => n),
      edges: edges.map(({ selected: _s, ...e }) => e),
    };
  }, [local, nodes, edges, variables, flow, original, source]);

  function step(redo: boolean) {
    if (!local || locked || !current.current) return;
    const next = (redo ? future : past).current.pop();
    if (!next) return;
    (redo ? past : future).current.push(current.current);
    current.current = next;
    restore(next);
  }
  const history = live ?? {
    canUndo: local && past.current.length > 0,
    canRedo: local && future.current.length > 0,
    undo: () => step(false),
    redo: () => step(true),
  };
  useLayoutEffect(() => {
    function keys(e: KeyboardEvent) {
      if (
        locked ||
        !commandKey(e) ||
        dialogOpen() ||
        (e.target as HTMLElement)?.closest?.("input,textarea,select,[contenteditable=true]")
      )
        return;
      const k = e.key.toLowerCase();
      if (k !== "z" && k !== "y") return;
      e.preventDefault();
      if (k === "y" || e.shiftKey) history.redo();
      else history.undo();
    }
    window.addEventListener("keydown", keys);
    return () => window.removeEventListener("keydown", keys);
  }, [history, locked]);
  return { ...history, source };
}
