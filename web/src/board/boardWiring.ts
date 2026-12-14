// The Board's side of the Flow (legacy boardWiring.ts): its instruments are the monitor blocks (where they sit,
// what is wired into them), and an instrument's + tap wires a block output into one.
import { useMemo, type Dispatch, type SetStateAction } from "react";
import { absolute } from "../flow/groups.ts";
import { isBlock, makeWire, portsOf, type BlockNode, type FlowNode, type Wire } from "../flow/flowModel.ts";
import type { Monitor } from "./boardLayout.ts";
import type { BlockDef, Graph } from "../protocol.ts";
import { instrumentMeta, type Sources, type TapPort } from "./host.ts";

/** Every monitor block on the canvas, by id: its instrument kind, the size and order its toolkit asks for, where it sits, what feeds it. */
export function monitorsOf(nodes: FlowNode[], edges: Wire[]): Record<string, Monitor> {
  const blocks = nodes.filter(isBlock);
  const sources = (n: BlockNode): Sources => {
    const out: Sources = {};
    for (const e of edges) {
      if (e.target !== n.id || !e.targetHandle) continue;
      const src = blocks.find((m) => m.id === e.source);
      const port = src && portsOf(src).outputs.find((p) => p.id === e.sourceHandle);
      out[e.targetHandle] = {
        label: `${e.source}.${e.sourceHandle}`,
        ...(port && port.unit ? { unit: port.unit } : {}),
      };
    }
    return out;
  };
  return Object.fromEntries(
    blocks
      .filter((n) => n.data.def.kind === "monitor" || !!n.data.def.instrument)
      .map((n) => {
        const kind = n.data.def.instrument ?? "graph";
        return [
          n.id,
          {
            kind,
            ...(n.data.def.group ? { group: n.data.def.group } : {}),
            params: n.data.params,
            ...instrumentMeta(kind),
            ...absolute(n, nodes),
            inputs: portsOf(n).inputs.map((p) => p.id),
            sources: sources(n),
          },
        ];
      }),
  );
}

/** The ids of a saved flow's monitor blocks (its Board's instruments), before its canvas is built: the blocks whose
 *  type the catalogue says is a monitor or has an instrument. A block of a type it lacks is not known to be one. */
export function monitorIdsOf(graph: Graph, defs: readonly BlockDef[]): string[] {
  const monitor = new Set(defs.filter((d) => d.kind === "monitor" || !!d.instrument).map((d) => d.type));
  return graph.nodes.filter((n) => monitor.has(n.type)).map((n) => n.id);
}

/** What an instrument's + tap offers: every block output that carries numbers. */
export function tapsOf(nodes: FlowNode[]): TapPort[] {
  return nodes.filter(isBlock).flatMap((n) =>
    portsOf(n)
      .outputs.filter((p) => (p.type ?? "signal") !== "step" && p.type !== "text")
      .map((p) => ({ id: `${n.id}\u0000${p.id}`, label: `${n.id}.${p.id}`, ...(p.unit ? { unit: p.unit } : {}) })),
  );
}

export function useBoardWiring(
  nodes: FlowNode[],
  edges: Wire[],
  setNodes: Dispatch<SetStateAction<FlowNode[]>>,
  setEdges: Dispatch<SetStateAction<Wire[]>>,
  log: (level: "info" | "warn" | "error", text: string) => void,
) {
  const monitors = useMemo(() => monitorsOf(nodes, edges), [nodes, edges]);
  const taps = useMemo(() => tapsOf(nodes), [nodes]);
  // + tap: wire output `id` into the monitor's first free input; if all are used and its inputs
  // follow an `inputs` count (ports_from = "inputs"), add one.
  const tap = (monitor: string, id: string) => {
    const [source, sourceHandle] = id.split("\u0000");
    const node = nodes.find((n) => n.id === monitor);
    if (!node || !isBlock(node)) return;
    const inputs = portsOf(node).inputs.map((p) => p.id);
    const used = new Set(edges.filter((e) => e.target === monitor).map((e) => e.targetHandle));
    if (edges.some((e) => e.target === monitor && e.source === source && e.sourceHandle === sourceHandle)) return;
    let input = inputs.find((i) => !used.has(i));
    if (!input) {
      if (node.data.def.ports_from !== "inputs")
        return log("warn", `${monitor} has no free input to tap ${source}.${sourceHandle}`);
      if (inputs.length >= 26)
        return log("warn", `${monitor} has 26 inputs, all wired: remove one to tap ${source}.${sourceHandle}`);
      input = String.fromCharCode(97 + inputs.length);
      setNodes((ns) =>
        ns.map((n) =>
          n.id === monitor && isBlock(n)
            ? { ...n, data: { ...n.data, params: { ...n.data.params, inputs: inputs.length + 1 } } }
            : n,
        ),
      );
    }
    setEdges((es) => [...es, makeWire({ source, sourceHandle, target: monitor, targetHandle: input }, "signal")]);
    log("info", `tap ${source}.${sourceHandle} → ${monitor}.${input}`);
  };
  return { monitors, taps, tap };
}

/** What the Board's head shows while its drawer is hidden (Commander): the latest number of the first four monitors
 *  with one input, each with its unit, if its source has one. */
export const readoutsOf = (
  monitors: Record<string, Monitor>,
  latest: Record<string, number | string | number[]>,
): (readonly [string, number, string | undefined])[] =>
  Object.keys(monitors)
    .flatMap((k) => {
      const v = latest[k],
        m = monitors[k];
      return typeof v === "number" && m.inputs?.length === 1 ? [[k, v, m.sources?.[m.inputs[0]]?.unit] as const] : []; // one input: one reading
    })
    .slice(0, 4);
