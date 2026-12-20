// The marks are view state. Report graph coordinates, never viewport pixels
// or locally rendered labels, and keep the peer selection out of React Flow's
// own selection, clipboard, history and saved graph.
import { personColor } from "@paperboatlab/ui";
import { useReactFlow, useStore, ViewportPortal } from "@xyflow/react";
import { useEffect, useRef, useState, type RefObject } from "react";
import { askLive } from "../hubs.ts";
import { WINDOW_ID } from "../presence.ts";

export type Room = { hub: string; path: string; session: string };
type Peer = {
  window: string;
  name: string;
  color: number;
  canvas: { point: [number, number] | null; selection: string[] };
};
export function FlowPeers({
  room: { hub, path, session },
  level,
  selection,
  wrap,
}: {
  room: Room;
  level: string | null;
  selection: string[];
  wrap: RefObject<HTMLDivElement | null>;
}) {
  const graph = useReactFlow();
  const selected = useRef(selection);
  selected.current = selection;
  const [peers, setPeers] = useState<Peer[]>([]);
  const zoom = useStore((s) => s.transform[2]);
  useEffect(() => {
    const root = wrap.current;
    if (!root) return;
    const abort = new AbortController();
    let pointer: { x: number; y: number } | null = null;
    function move(e: PointerEvent) {
      pointer = { x: e.clientX, y: e.clientY };
    }
    function leave() {
      pointer = null;
    }
    root.addEventListener("pointermove", move);
    root.addEventListener("pointerleave", leave);
    window.addEventListener("blur", leave);
    let timer: number;
    let previous = "";
    async function poll() {
      if (abort.signal.aborted) return;
      const pos = pointer && graph.screenToFlowPosition(pointer, { snapToGrid: false });
      const canvas = {
        level: level ?? "",
        point: pos ? [pos.x, pos.y] : null,
        selection: selected.current.slice(0, 256),
      };
      let delay = 110;
      try {
        const response = await askLive(
          hub,
          path,
          { route: "canvas", window: WINDOW_ID, session, canvas },
          false,
          abort.signal,
        );
        if (abort.signal.aborted) return;
        const next: Peer[] = response.status === 200 && Array.isArray(response.body?.peers) ? response.body.peers : [];
        const key = JSON.stringify(next);
        if (key !== previous) {
          previous = key;
          setPeers(next);
        }
        if (!next.length) delay = 350;
      } catch {
        previous = "";
        setPeers([]);
        delay = 1000;
      }
      if (!abort.signal.aborted) timer = window.setTimeout(poll, delay);
    }
    void poll();
    return () => {
      abort.abort();
      window.clearTimeout(timer);
      root.removeEventListener("pointermove", move);
      root.removeEventListener("pointerleave", leave);
      window.removeEventListener("blur", leave);
    };
  }, [graph, hub, path, session, level, wrap]);
  if (!peers.length) return null;
  const wires = new Map<string, string>();
  for (const e of wrap.current?.querySelectorAll<SVGGElement>(".react-flow__edge[data-id]") ?? []) {
    const d = e.querySelector(".react-flow__edge-path")?.getAttribute("d");
    if (d) wires.set(e.dataset.id!, d);
  }
  return (
    <ViewportPortal>
      {peers.map((p) => {
        const color = personColor(p.color);
        const point = p.canvas.point;
        return (
          <div key={p.window} className="flow-peer" aria-hidden="true" style={{ color }}>
            {p.canvas.selection.map((id) => {
              if (id.startsWith("wire:")) {
                const d = wires.get(id.slice(5));
                return d ? (
                  <svg key={id} className="flow-peer-wire" width="1" height="1">
                    <path d={d} stroke="currentColor" strokeWidth={4 / zoom} fill="none" />
                  </svg>
                ) : null;
              }
              const node = graph.getInternalNode(id);
              if (!node || node.hidden) return null;
              const { x, y } = node.internals.positionAbsolute;
              return (
                <span
                  key={id}
                  className="flow-peer-selection"
                  data-block={id}
                  style={{
                    left: x,
                    top: y,
                    width: node.measured.width,
                    height: node.measured.height,
                    outlineWidth: 2 / zoom,
                    outlineOffset: 3 / zoom,
                  }}
                />
              );
            })}
            {point && (
              <span
                className="flow-peer-pointer"
                style={{ transform: `translate(${point[0]}px, ${point[1]}px) scale(${1 / zoom})` }}
              >
                <span>{p.name}</span>
              </span>
            )}
          </div>
        );
      })}
    </ViewportPortal>
  );
}
