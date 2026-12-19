// The Flow page's panel: its head (the file, whether it is saved, how many blocks and wires), its tools (Arrange, Add
// block) and the canvas (FlowEditor.tsx) with what it reads from the page: the last run's marks and the variables; View ›
// Sample times over it.
import { Key, Panel } from "@paperboatlab/ui";
import type { ComponentProps, ContextType, MutableRefObject, RefObject } from "react";
import { HELP } from "../docs.ts";
import type { EngineState } from "../engine.ts";
import { FlowEditor } from "./FlowEditor.tsx";
import { OnBlocks, RunStates, Vars } from "./flowContexts.ts";
import { canArrangeFlow } from "./flowLayout.ts";
import { isBlock } from "./flowModel.ts";
import { isPortType } from "./portBlocks.ts";
import { SampleTimes } from "./SampleTimes.tsx";

/** The canvas's props, and: `inert`: another page is in view (Navigator); `focus`: this one is; `drawer`: its fit as a
 *  side panel (Lookout); `file`: the file's name, and `where` it is; `dirty`: it has changes not saved; `locked`: why
 *  it can't be edited ("" while it can); `onLibrary`: Add block; `body`, `mouse`: the canvas's box and the pointer over
 *  it (quick add's place); `runStates`, `onBlocks`, `vars`: what it reads; `sampleTimes`: View › Sample times, if on. */
export function FlowPanel({
  inert,
  focus,
  drawer,
  file,
  where,
  dirty,
  sharing,
  locked,
  onLibrary,
  body,
  mouse,
  runStates,
  onBlocks,
  vars,
  sampleTimes,
  ...editor
}: ComponentProps<typeof FlowEditor> & {
  inert: boolean;
  focus: boolean;
  drawer: Partial<ComponentProps<typeof Panel>>;
  file: string;
  where: string;
  dirty: boolean;
  sharing?: { label: string; title: string; click: () => void };
  locked: string;
  onLibrary: () => void;
  body: RefObject<HTMLDivElement | null>;
  mouse: MutableRefObject<{ x: number; y: number } | null>;
  runStates: ContextType<typeof RunStates>;
  onBlocks: ContextType<typeof OnBlocks>;
  vars: ContextType<typeof Vars>;
  sampleTimes: EngineState["sampleTimes"] | undefined;
}) {
  const { nodes, edges } = editor;
  const blockCount = nodes.filter((n) => isBlock(n) && !isPortType(n.data.def.type)).length;
  return (
    <div className="pg pg-flow" inert={inert}>
      <Panel
        help={HELP.flow}
        name="Flow"
        side="right"
        width={480}
        icon="a-flow"
        focus={focus}
        count={blockCount}
        {...drawer}
        head={
          <small className="sum" title={where}>
            <b className="fname">
              {file}
              {dirty && <i className="dirty" aria-label="changes not saved" />}
            </b>
            {` · ${blockCount} ${blockCount === 1 ? "block" : "blocks"} · ${edges.length} ${edges.length === 1 ? "wire" : "wires"}`}
          </small>
        }
        tools={
          <>
            {sharing && (
              <Key size="sm" kind="quiet" title={sharing.title} onClick={sharing.click}>
                {sharing.label}
              </Key>
            )}
            <span title={locked || "Arrange the blocks along their wires"}>
              <Key
                size="sm"
                kind="quiet"
                disabled={!!locked || !canArrangeFlow(nodes, editor.level)}
                onClick={() => editor.controls.current?.arrange()}
              >
                Arrange
              </Key>
            </span>
            <span title={locked || "Browse the block library (quick add at the cursor: / or double-click the canvas)"}>
              <Key size="sm" kind="quiet" icon="add" disabled={!!locked} onClick={onLibrary}>
                Add block
              </Key>
            </span>
          </>
        }
      >
        <div
          ref={body}
          className="page-body"
          onPointerMove={(e) => (mouse.current = { x: e.clientX, y: e.clientY })}
          onPointerLeave={() => (mouse.current = null)}
        >
          <RunStates.Provider value={runStates}>
            <OnBlocks.Provider value={onBlocks}>
              <Vars.Provider value={vars}>
                <FlowEditor {...editor} />
              </Vars.Provider>
            </OnBlocks.Provider>
          </RunStates.Provider>
          {sampleTimes && <SampleTimes times={sampleTimes} />}
        </div>
      </Panel>
    </div>
  );
}
