// Save results… (simplicial#466; the results format's mockup, section 2): the run notch's ⋯, Run › Save results…
// (Ctrl Alt S) and a Scope's ⋯ › Export open it. The name, every monitor or some, the flow's variables and the station's
// props as parameters, only the visible range (from a Scope); the engine writes the file from the run's results as it
// kept them, every sample (saveResults.ts). Built from the kit's parts (simplicial#554): Dialog, Settings' rows and
// Switch, the well and its error, ChoiceList, Pill; no stylesheet of its own. A name that is taken asks before it
// replaces the file, Cancel the default; the engine answers that it is taken and replaces only when told to.
import { useEffect, useMemo, useRef, useState } from "react";
import {
  type Ask,
  AskDialog,
  ChoiceList,
  Dialog,
  Key,
  Pill,
  SettingRow,
  SettingsSection,
  Switch,
} from "@paperboatlab/ui";
import type { RunState } from "./engine.ts";
import { carriesText, everyText, nameProblem, rangeText, resultsName, type ResultsChoice } from "./saveResults.ts";
import { HELP } from "./docs.ts";

declare const __VERSION__: string;

/** The engine's answer to a name that is taken (hub_routes.cpp's results_save): the page then asks. */
export const RESULTS_EXISTS = "simplicial.msg.results-exists";
/** Its answer to a range with no sample in it (#574): said beside the range. */
const NO_SAMPLES = "simplicial.msg.results-no-samples";

export type SaveResultsAsk = {
  /** A Scope's Export: that monitor first, and the time it shows (null in xy and fft). */
  monitor?: string;
  range?: readonly [number, number] | null;
};

export function SaveResultsDialog({
  run,
  monitors,
  flowPath,
  fidelity,
  ask,
  onSave,
  onClose,
}: {
  run: RunState;
  /** The flow's monitors, by name, in the Board's order. */
  monitors: readonly string[];
  flowPath?: string | null;
  /** The run's solver and step, as the notch says them ("RK45 · dt 0.01 s"). */
  fidelity: string;
  ask: SaveResultsAsk;
  /** Writes it, over a file already there only with `replace`; a refusal's words are thrown (its message's id as `msg`:
   *  RESULTS_EXISTS for a name that is taken). */
  onSave: (choice: ResultsChoice, replace: boolean) => Promise<void>;
  onClose: () => void;
}) {
  const [path, setPath] = useState(() => resultsName(flowPath));
  const [every, setEvery] = useState(!ask.monitor);
  const [picked, setPicked] = useState<string[]>(() => (ask.monitor ? [ask.monitor] : [...monitors]));
  const [parameters, setParameters] = useState(true);
  const [only, setOnly] = useState(false);
  const [busy, setBusy] = useState(false);
  const [why, setWhy] = useState("");
  const [rangeWhy, setRangeWhy] = useState("");
  const [taken, setTaken] = useState(false);
  useEffect(() => setRangeWhy(""), [every, picked, only]); // another choice may have samples there
  const nameWhy = nameProblem(path);
  const problem = nameWhy || (!every && !picked.length ? "Pick a monitor" : "");
  const save = async (replace = false) => {
    if (problem || busy) return;
    setBusy(true);
    setWhy("");
    setRangeWhy("");
    setTaken(false);
    try {
      await onSave(
        {
          path: path.trim(),
          monitors: every ? null : monitors.filter((m) => picked.includes(m)),
          range: only && ask.range ? ask.range : null,
          parameters,
        },
        replace,
      );
    } catch (e) {
      const err = e as Error & { msg?: string };
      if (err.msg === RESULTS_EXISTS) setTaken(true);
      else if (err.msg === NO_SAMPLES) setRangeWhy(err.message);
      else setWhy(err.message);
      setBusy(false);
    }
  };
  // the kit's confirm: a danger key, the focus on Cancel. One object while it is open, so it isn't opened again each render
  const saving = useRef(save);
  saving.current = save;
  const replaceAsk = useMemo<Ask>(
    () => ({
      title: "Replace the file?",
      note: `${path.trim()} is already in this folder or hub. Replacing it can't be undone.`,
      ok: "Replace",
      danger: true,
      run: () => void saving.current(true),
    }),
    [path],
  );
  const version = typeof __VERSION__ === "string" ? __VERSION__ : "";
  return (
    <>
      <Dialog
        help={HELP["run-controls"]}
        title="Save results"
        focus='input[aria-label="Name"]'
        className="save-results"
        wide
        onClose={() => !busy && onClose()}
        foot={why ? <span className="field-error">{why}</span> : undefined}
        actions={
          <>
            <span title={problem || undefined}>
              <Key kind="primary" disabled={!!problem || busy} onClick={() => void save()}>
                Save
              </Key>
            </span>
            <Key disabled={busy} onClick={onClose}>
              Cancel
            </Key>
          </>
        }
      >
        <SettingsSection title="File">
          <SettingRow
            label="Name"
            hint={nameWhy ? <span className="field-error">{nameWhy}</span> : "in this folder or hub"}
          >
            <input
              className={`well${nameWhy ? " error" : ""}`}
              aria-label="Name"
              size={30}
              value={path}
              spellCheck={false}
              onChange={(e) => setPath(e.target.value)}
              onKeyDown={(e) => e.key === "Enter" && void save()}
            />
          </SettingRow>
        </SettingsSection>
        <SettingsSection title="What it holds">
          <SettingRow label="Every monitor" hint={everyText(monitors.length, run.results)}>
            <Switch label="Every monitor" checked={every} onChange={setEvery} />
          </SettingRow>
          {!every && (
            <ChoiceList
              label="Monitors"
              multiple
              look="line"
              rows={monitors.map((m) => ({ key: m, head: m }))}
              chosen={picked}
              onChoose={(m) => setPicked(picked.includes(m) ? picked.filter((x) => x !== m) : [...picked, m])}
            />
          )}
          <SettingRow label="Parameters" hint="the flow's variables and the station's props">
            <Switch label="Parameters" checked={parameters} onChange={setParameters} />
          </SettingRow>
          {ask.range && (
            <SettingRow
              label="Only the visible range"
              hint={only && rangeWhy ? <span className="field-error">{rangeWhy}</span> : rangeText(ask.range)}
            >
              <Switch label="Only the visible range" checked={only} onChange={setOnly} />
            </SettingRow>
          )}
          <SettingRow label="Carries" hint={carriesText(fidelity, version)}>
            {run.results?.guaranteed && <Pill label="guaranteed" />}
          </SettingRow>
        </SettingsSection>
      </Dialog>
      {taken && <AskDialog ask={replaceAsk} onClose={() => setTaken(false)} />}
    </>
  );
}
