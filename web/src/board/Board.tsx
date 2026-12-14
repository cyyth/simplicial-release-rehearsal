// The Board: the kit's (@paperboatlab/ui/board, julix#224), a grid of equal cells, with one instrument per monitor block
// on the Flow (which decides what exists), each S, M, L or XL. Decorations belong to the layout: sections, rules,
// labels with live values, the Console. Tabs (the panel's head shows them) each have their own grid. Where things sit
// comes from the flow's layout (kept in its .psf), else the station's (`catalog.board`), else the automatic order. The
// grid, Arrange and the tabs are the kit's; what is Simplicial's is each card's face (a toolkit's instrument, fed by the
// run), the Console's frame, and the words. Simplicial's instruments come from the Flow: they can't be removed on the
// Board, and nothing is dropped on it (both off, the kit's default).
import { Console, Key } from "@paperboatlab/ui";
import {
  arrange,
  Board as KitBoard,
  DEFAULT_COLUMNS,
  setSettings,
  type BoardWords,
  type DecoKind,
  type PlacedDeco,
} from "@paperboatlab/ui/board";
import { ImageInstrument, Instrument as Frame } from "@paperboatlab/ui/plot";
import { Component, useEffect, useMemo } from "react";
import { sceneOf, type EngineState } from "../engine.ts";
import type { BoardLayout, ClientMsg, ParamValue, Variables } from "../protocol.ts";
import type { Monitor } from "./boardLayout.ts";
import { fallbackView, missingPart } from "./fallback.ts";
import { instrumentFor, vectorText, type InstrumentProps, type InstrumentRenderer, type TapPort } from "./host.ts";
import { reloadParts, usePartsVersion } from "./toolkits.ts";

/** What Arrange offers to add: the kit's four, and the Console. */
const ADD: DecoKind[] = ["section", "label", "hline", "vline", "console"];
const WORDS: Partial<BoardWords> = {
  hint: "Drag an instrument or decoration to a cell (or focus it and use the arrow keys); double-click text to edit it.",
  reset: "Back to the station's layout, or the automatic one",
  given: "This is the station's layout",
};
const EMPTY =
  "Add a monitor block (a Graph, a Display, a Scope) on the Flow: its instrument shows here, and a run fills it.";

/** A monitor's value at the replay playhead, else the latest one the run sent. */
function latestOf(state: EngineState, name: string): unknown {
  if (!state.replay?.active) return state.latest[name];
  const values = state.traces.valuesAt(name, state.replay.time);
  const list = values ? Object.values(values) : [];
  return list.length ? list[list.length - 1] : state.latest[name];
}

/** A kind nothing registered (a toolkit whose web part isn't loaded): a picture in the kit's Image face, else its kind
 *  and raw latest value (fallback.ts). */
function Fallback({ name, kind, latest, idle }: InstrumentProps) {
  const view = fallbackView(latest);
  if ("picture" in view) return <ImageInstrument name={name} detail={kind} src={view.picture} idle={idle} />;
  return (
    <Frame name={name} detail={kind} idle={idle} className="fallback">
      <output>{view.text}</output>
    </Frame>
  );
}

/** An instrument's face; one that throws while it draws (an installed toolkit's web part, #400) shows as the Fallback,
 *  alone: uncaught, the error would unmount the whole page. */
class Face extends Component<InstrumentProps & { renderer: InstrumentRenderer }, { failed: boolean }> {
  state = { failed: false };
  static getDerivedStateFromError = () => ({ failed: true });
  componentDidCatch(e: unknown) {
    console.warn(`the "${this.props.kind}" face failed: ${e instanceof Error ? e.message : String(e)}`);
  }
  render() {
    const { renderer, ...props } = this.props;
    const Renderer = this.state.failed ? Fallback : renderer;
    return <Renderer {...props} />;
  }
}

/** Under a Fallback whose monitor comes from an optional toolkit (paperboat#452): that toolkit's face isn't loaded,
 *  and Install (Run › Toolkits…) when the toolkit isn't installed here (a station module links it from the build image). */
function MissingPart({
  toolkit,
  installed,
  onToolkits,
}: {
  toolkit: string;
  installed: boolean;
  onToolkits?: (toolkit: string) => void;
}) {
  return (
    // biome-ignore lint/a11y/useKeyWithClickEvents: only keeps a click on its keys from reaching the card
    <p className="missing-part" onClick={(e) => e.stopPropagation()}>
      <span>{installed ? `${toolkit}'s face didn't load` : `${toolkit}'s face isn't installed`}</span>
      {!installed && (
        <Key
          size="sm"
          title="The faces placed since the page opened (a station's module built since)"
          onClick={reloadParts}
        >
          Load again
        </Key>
      )}
      {!installed && onToolkits && (
        <Key size="sm" onClick={() => onToolkits(toolkit)}>
          Install…
        </Key>
      )}
    </p>
  );
}

export type BoardProps = {
  state: EngineState;
  send: (m: ClientMsg) => void;
  monitors: Record<string, Monitor>;
  /** The layout drawn: the flow's, else the station's. */
  layout: BoardLayout | undefined;
  /** The flow has a layout of its own (Reset layout goes back to the station's). */
  custom: boolean;
  /** A change of the flow's layout (undefined: back to the station's). */
  onSave: (next: BoardLayout | undefined) => void;
  arrange: boolean;
  tab: string;
  onTab: (tab: string) => void;
  onBlock: (id: string) => void;
  taps: readonly TapPort[];
  onTap: (monitor: string, id: string) => void;
  /** Run › Toolkits…: a missing toolkit's Install (paperboat#452), for that toolkit. */
  onToolkits?: (toolkit: string) => void;
  /** Save results… from an instrument's Export (a Scope's): its monitor and the time it shows. */
  saveResults?: { why: string; run: (monitor: string, range: [number, number] | null) => void };
};

export function Board({
  state,
  send,
  monitors,
  layout,
  custom,
  onSave: commit,
  arrange: arranging,
  tab,
  onTab,
  onBlock,
  taps,
  onTap,
  onToolkits,
  saveResults,
}: BoardProps) {
  // the toolkits' parts placed since the page loaded: a station's hello (its module built) or a toolkit installed says
  // the toolkits again, and the parts are loaded then; the Board draws again with each that registers (QA B1)
  usePartsVersion();
  useEffect(() => reloadParts(), [state.toolkits]);

  // What a label's `{name}` reads, and the value chips Arrange offers: every monitor (a dash before a run; at a replay
  // playhead, its value then), then the run's other values; a variable's where no monitor has the name.
  const latest = useMemo(() => {
    const out: Record<string, unknown> = {};
    for (const name of Object.keys(monitors)) out[name] = latestOf(state, name);
    for (const [name, v] of Object.entries(state.latest)) if (!(name in out)) out[name] = v;
    return out;
  }, [monitors, state]);
  const vars = useMemo(() => varValues(state.variables, state.varValues), [state.variables, state.varValues]);
  const scene = sceneOf(state);
  // At a replay playhead, instruments see the run up to it: a Scope or Graph draws the traces so far, as live.
  const replay = state.replay?.active ? state.replay : null;
  const atPlayhead = useMemo(
    () =>
      replay
        ? {
            ...state,
            traces: state.traces.until(replay.time),
            traceVersion: state.traceVersion + replay.time / (replay.to + 1),
          }
        : state,
    [state, replay],
  );
  // an instrument's own settings (a Scope's mode) kept in the layout, recorded at the layout's own columns
  const settle = (block: string, next: InstrumentProps["settings"]) =>
    commit(setSettings(arrange(monitors, layout, layout?.columns ?? DEFAULT_COLUMNS), block, next));

  const frame = (d: PlacedDeco) =>
    d.kind === "console" ? (
      <Console logs={state.logs} onBlock={onBlock} />
    ) : (
      <div className="deco-later">
        {d.kind === "station" ? "The Station's view" : "Variable controls"}: not on the Board in v0.1 yet
      </div>
    );

  return (
    <KitBoard<Monitor>
      cards={monitors}
      layout={layout}
      custom={custom}
      onLayout={commit}
      arrange={arranging}
      tab={tab}
      onTab={onTab}
      empty={EMPTY}
      add={ADD}
      words={WORDS}
      latest={latest}
      vars={vars}
      frame={frame}
      face={(p, m) => {
        const value = latest[p.block];
        const Renderer = instrumentFor(m.kind) ?? Fallback;
        const missing = Renderer === Fallback ? missingPart(m.group, state.toolkits) : undefined;
        return (
          <>
            <Face
              key={m.kind}
              renderer={Renderer}
              name={p.block}
              kind={m.kind}
              latest={value}
              idle={value === undefined}
              vector={vectorText(value, state.vectorComponents[p.block])}
              state={atPlayhead}
              scene={scene}
              send={send}
              params={m.params as Record<string, ParamValue> | undefined}
              size={p.size}
              inputs={m.inputs ?? []}
              sources={m.sources ?? {}}
              settings={p.settings}
              onSettings={(next) => settle(p.block, next)}
              taps={taps}
              onTap={(id) => onTap(p.block, id)}
              saveResults={saveResults && { why: saveResults.why, run: (range) => saveResults.run(p.block, range) }}
            />
            {missing && <MissingPart {...missing} onToolkits={onToolkits} />}
          </>
        );
      }}
    />
  );
}

/** What a `{name}` in a label reads for a variable: the engine's resolved value, else a plain variable's own. */
export function varValues(list: Variables, values: Record<string, unknown>): Record<string, unknown> {
  return { ...Object.fromEntries(list.filter((v) => !v.expr).map((v) => [v.name, v.value])), ...values };
}
