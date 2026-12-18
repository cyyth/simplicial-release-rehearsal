// The Variables card (rebrand: Julix's `.vrow`, the kit's VariableList): a row per variable, by group, its type line under
// its name and its value at the right. + Variable (in its head) adds one and opens it; an open row edits its name, type, value or
// formula, unit and tunable, and removes it. A rename follows the variable into other formulas and the Flow's bound
// params. The list is the session's: the page tells the station (variables.set), which checks it and resolves the formulas.
// Under them, another app's live variables (Julix's session), read-only: bound like any variable, and a name the flow
// also has is the flow's (Simulink's model workspace over the base workspace).
import {
  Key,
  NumberField,
  Panel,
  RemoveKey,
  Segmented,
  Select,
  Switch,
  VariableGroup,
  VariableList,
  VariableRow,
  typeLine,
  valueText,
} from "@paperboatlab/ui";
import { badName, emptyOf } from "@paperboatlab/ui/canvas";
import { useState } from "react";
import type { Variable, Variables as List } from "./protocol.ts";
import { liveRows, newVariable, sourceLabel, withVariable } from "./variableEdits.ts";
import { HELP } from "./docs.ts";
import { PAGES_MIN, VARS_W } from "./windowLayout.ts";

const TYPES: Variable["type"][] = ["number", "boolean", "text", "enum", "matrix"];

export function Variables({
  hidden,
  width = VARS_W,
  onWidth,
  overlay,
  onFold,
  onHidden,
  list,
  values,
  error,
  locked,
  readOnly,
  onChange,
  onHover,
  renameError,
  starter,
  changed,
  station,
  live = [],
  liveFrom = "",
}: {
  hidden: boolean;
  /** Its open width, and the drag of its edge that changes it (the kit's Panel). */
  width?: number;
  onWidth?: (width: number) => void;
  /** Folded for want of room and opened again: over the pages (the kit's usePanelFit). */
  overlay?: boolean;
  /** The overlay put away (Esc, a click in the pages): usePanelFit's `fold`. */
  onFold?: () => void;
  onHidden: (hidden: boolean) => void;
  list: List;
  /** What the station resolved them to (a formula's value). */
  values: Record<string, unknown>;
  error?: { text: string; at?: string } | null;
  /** A run is going: the list waits for it (a tunable one's value still changes). */
  locked: boolean;
  /** Why nothing can change, a tunable one included: an example's window (paperboat#75). */
  readOnly?: string;
  /** One gesture, including the rename the Flow's bound params must follow. */
  onChange: (next: List, rename?: { from: string; to: string }) => void;
  renameError: (from: string, to: string) => string;
  /** The pointer is on a variable's row (null: off them all): the Flow marks the blocks that use it. */
  onHover: (name: string | null) => void;
  /** The station's own variables as it started, the names this flow changed (a dot; Reset to the station's), its name. */
  starter: List;
  changed: ReadonlySet<string>;
  station: string;
  /** Another app's live variables (variables.remote), and who sent them ("julix"). */
  live?: List;
  liveFrom?: string;
}) {
  const [open, setOpen] = useState<string | null>(null);
  const fixed = (v: Variable) => !!readOnly || (locked && !v.tunable);
  const groups = new Map<string, List>();
  for (const v of list) groups.set(v.group ?? "", [...(groups.get(v.group ?? "") ?? []), v]);
  const add = () => {
    const v = newVariable(list);
    onChange([...list, v]);
    setOpen(v.name);
  };
  return (
    <Panel
      help={HELP.variables}
      name="Variables"
      side="right"
      width={width}
      onWidth={onWidth}
      mainMin={PAGES_MIN}
      defaultWidth={VARS_W}
      icon="a-variables"
      count={list.length}
      hidden={hidden}
      overlay={overlay}
      onFold={onFold}
      onHidden={onHidden}
      tools={
        <>
          <Key
            size="sm"
            kind="quiet"
            icon="add"
            disabled={locked || !!readOnly}
            title={readOnly || (locked ? "Wait for the run to end" : "A new variable, to bind to blocks' params")}
            onClick={add}
          >
            Variable
          </Key>
        </>
      }
    >
      {!list.length && !live.length && (
        <p className="vnone">No variables yet: add one, then bind a block's param to it</p>
      )}
      <VariableList>
        {[...groups].map(([g, vs]) => (
          <VariableGroup key={g} title={g || undefined}>
            {vs.map((v) => {
              const shown = v.expr ? values[v.name] : (v.value ?? values[v.name]);
              const theirs = changed.has(v.name) ? starter.find((x) => x.name === v.name) : undefined;
              return (
                <div
                  key={v.name}
                  className={theirs ? "var-ov" : "var-own"}
                  title={
                    theirs
                      ? `Changed by this flow; ${station} says ${theirs.expr ? `ƒ ${theirs.expr}` : valueText(theirs.value, theirs.type)}`
                      : undefined
                  }
                >
                  <VariableRow
                    key={v.name}
                    name={v.name}
                    type={typeLine(v)}
                    value={valueText(shown, v.type)}
                    open={open === v.name}
                    off={fixed(v)}
                    why={readOnly || (fixed(v) ? "Not tunable: it changes after the run" : v.note)}
                    error={error?.at === v.name ? error.text : undefined}
                    onOpen={() => setOpen(open === v.name ? null : v.name)}
                    onDismiss={() => setOpen(null)}
                    onHover={(on) => onHover(on ? v.name : null)}
                  >
                    <Editor
                      v={v}
                      list={list}
                      renameError={renameError}
                      locked={fixed(v)}
                      onChange={(next) => {
                        const rename = next.name !== v.name ? { from: v.name, to: next.name } : undefined;
                        onChange(withVariable(list, v.name, next), rename);
                        if (rename) setOpen(next.name);
                      }}
                      onRemove={() => {
                        onChange(list.filter((x) => x.name !== v.name));
                        setOpen(null);
                      }}
                      onReset={theirs && (() => onChange(list.map((x) => (x.name === v.name ? theirs : x))))}
                    />
                  </VariableRow>
                </div>
              );
            })}
          </VariableGroup>
        ))}
        {live.length > 0 && (
          <VariableGroup title={`From ${sourceLabel(liveFrom)}`} detail="read-only">
            {liveRows(list, live).map(({ v, shadowed }) => (
              <VariableRow
                key={`live:${v.name}`}
                name={v.name}
                type={typeLine(v)}
                value={v.value !== undefined ? valueText(v.value, v.type) : "—"}
                live
                off={shadowed || v.value === undefined}
                why={
                  shadowed
                    ? `The flow's own ${v.name} is used`
                    : (v.note ?? `${sourceLabel(liveFrom)}'s, as it last ran: not saved in the flow`)
                }
                onHover={(on) => onHover(on ? v.name : null)}
              />
            ))}
          </VariableGroup>
        )}
      </VariableList>
      {error && !error.at && <p className="verr">{error.text}</p>}
      <div className="vfoot">Shared by the Station and the Flow</div>
    </Panel>
  );
}

/** An open row: its name, type, value (or a number's or boolean's formula), unit, tunable; Remove. */
function Editor({
  v,
  list,
  locked,
  onChange,
  renameError,
  onRemove,
  onReset,
}: {
  v: Variable;
  list: List;
  locked: boolean;
  onChange: (v: Variable) => void;
  renameError: (from: string, to: string) => string;
  onRemove: () => void;
  onReset?: () => void;
}) {
  const [name, setName] = useState(v.name);
  const nameError = name === v.name ? "" : badName(name, list, v.name) || renameError(v.name, name);
  const formula = v.expr !== undefined;
  const set = (patch: Partial<Variable>) => onChange({ ...v, ...patch });
  const retype = (type: Variable["type"]) => {
    const { expr: _e, unit: _u, options: _o, tunable: _t, ...rest } = v;
    const options = type === "enum" ? (v.options?.length ? v.options : ["a", "b"]) : undefined;
    onChange({ ...rest, type, value: emptyOf(type, options), ...(options ? { options } : {}) });
  };
  return (
    <div className="vedit" inert={locked}>
      <label>
        <span>name</span>
        <input
          className={`well mono sm${nameError ? " error" : ""}`}
          value={name}
          aria-invalid={!!nameError}
          onChange={(e) => setName(e.target.value)}
          onBlur={() => {
            if (!nameError && name !== v.name) set({ name });
          }}
          onKeyDown={(e) => {
            if (e.key === "Enter") e.currentTarget.blur();
            if (e.key === "Escape") {
              setName(v.name);
              e.currentTarget.blur();
            }
          }}
        />
      </label>
      {nameError && <p className="field-error">{nameError}</p>}
      <div className="vedit-type">
        <span>type</span>
        <Select
          label="Type"
          size="sm"
          value={v.type}
          onChange={retype}
          options={TYPES.map((t) => ({ value: t, label: t }))}
        />
      </div>
      {(v.type === "number" || v.type === "boolean") && (
        <Segmented
          label="Value or formula"
          value={formula ? "formula" : "value"}
          onChange={(m) =>
            m === "formula"
              ? set({ expr: String(v.value ?? emptyOf(v.type)), value: undefined, tunable: undefined })
              : onChange({ ...v, expr: undefined, value: emptyOf(v.type) })
          }
          options={[
            { value: "value", label: "value" },
            { value: "formula", label: "ƒ formula" },
          ]}
        />
      )}
      <label>
        <span>{formula ? "ƒ" : "value"}</span>
        {formula ? (
          <input
            className="well mono sm"
            defaultValue={v.expr}
            key={`f${v.name}:${v.expr}`}
            placeholder="kp / 5"
            onBlur={(e) => set({ expr: e.target.value })}
            onKeyDown={(e) => e.key === "Enter" && e.currentTarget.blur()}
          />
        ) : v.type === "number" ? (
          <NumberField
            className="well mono sm"
            value={typeof v.value === "number" ? v.value : 0}
            onChange={(n) => set({ value: n })}
          />
        ) : v.type === "boolean" ? (
          <Switch
            label={`${v.name}: ${v.value ? "on" : "off"}`}
            checked={!!v.value}
            onChange={(on) => set({ value: on })}
          />
        ) : v.type === "enum" ? (
          <Select
            label={`${v.name} value`}
            size="sm"
            value={String(v.value ?? "")}
            onChange={(value) => set({ value })}
            options={(v.options ?? []).map((o) => ({ value: o, label: o }))}
          />
        ) : (
          <input
            className="well mono sm"
            defaultValue={String(v.value ?? "")}
            key={`v${v.name}${v.type}`}
            placeholder={v.type === "matrix" ? "1 0; 0 1" : ""}
            onBlur={(e) => set({ value: e.target.value })}
            onKeyDown={(e) => e.key === "Enter" && e.currentTarget.blur()}
          />
        )}
      </label>
      {v.type === "enum" && (
        <label>
          <span>options</span>
          <input
            className="well mono sm"
            defaultValue={(v.options ?? []).join(", ")}
            key={`o${v.name}`}
            placeholder="slow, fast"
            onBlur={(e) => {
              const options = e.target.value
                .split(",")
                .map((o) => o.trim())
                .filter(Boolean);
              if (options.length) set({ options, value: options.includes(String(v.value)) ? v.value : options[0] });
            }}
            onKeyDown={(e) => e.key === "Enter" && e.currentTarget.blur()}
          />
        </label>
      )}
      {v.type === "number" && (
        <label>
          <span>unit</span>
          <input
            className="well mono sm"
            defaultValue={v.unit ?? ""}
            key={`u${v.name}`}
            placeholder="m, N, rad"
            onBlur={(e) => set({ unit: e.target.value.trim() || undefined })}
            onKeyDown={(e) => e.key === "Enter" && e.currentTarget.blur()}
          />
        </label>
      )}
      <div className="vedit-foot">
        {(v.type === "number" || v.type === "boolean") && !formula && (
          <span
            className="vedit-tunable"
            title="It can change during a run: blocks bound to it take the new value live"
          >
            <Switch label="tunable" checked={!!v.tunable} onChange={(on) => set({ tunable: on || undefined })} />
            tunable
          </span>
        )}
        <span className="grow" />
        {onReset && (
          <Key size="sm" kind="quiet" onClick={onReset}>
            Reset to the station's
          </Key>
        )}
        <RemoveKey label={`Remove ${v.name}`} onClick={onRemove} />
      </div>
    </div>
  );
}
