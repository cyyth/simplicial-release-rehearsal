// Save results… (simplicial#466; the results format's mockup, section 2): the run notch's ⋯, Run › Save results…
// (Ctrl Alt S) and a Scope's ⋯ › Export open it. The name, every monitor or some, the flow's variables and the station's
// props as parameters, only the visible range (from a Scope); the engine writes the file from the run's results as it
// kept them, every sample (saveResults.ts).
import { useState } from "react";
import { Dialog, Key, SettingRow } from "@paperboatlab/ui";
import type { RunState } from "./engine.ts";
import { carriesText, everyText, nameProblem, rangeText, resultsName, type ResultsChoice } from "./saveResults.ts";
import { HELP } from "./docs.ts";

declare const __VERSION__: string;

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
  /** Writes it; a refusal's words are thrown. */
  onSave: (choice: ResultsChoice) => Promise<void>;
  onClose: () => void;
}) {
  const [path, setPath] = useState(() => resultsName(flowPath));
  const [every, setEvery] = useState(!ask.monitor);
  const [picked, setPicked] = useState<string[]>(() => (ask.monitor ? [ask.monitor] : [...monitors]));
  const [parameters, setParameters] = useState(true);
  const [only, setOnly] = useState(false);
  const [busy, setBusy] = useState(false);
  const [why, setWhy] = useState("");
  const problem = nameProblem(path) || (!every && !picked.length ? "Pick a monitor" : "");
  const save = async () => {
    if (problem || busy) return;
    setBusy(true);
    setWhy("");
    try {
      await onSave({
        path: path.trim(),
        monitors: every ? null : monitors.filter((m) => picked.includes(m)),
        range: only && ask.range ? ask.range : null,
        parameters,
      });
    } catch (e) {
      setWhy((e as Error).message);
      setBusy(false);
    }
  };
  const version = typeof __VERSION__ === "string" ? __VERSION__ : "";
  return (
    <Dialog
      help={HELP["run-controls"]}
      title="Save results"
      className="save-results"
      onClose={onClose}
      foot={why ? <span className="save-results-why">{why}</span> : undefined}
      actions={
        <>
          <span title={problem || undefined}>
            <Key kind="primary" disabled={!!problem || busy} onClick={() => void save()}>
              Save
            </Key>
          </span>
          <Key onClick={onClose}>Cancel</Key>
        </>
      }
    >
      <SettingRow label="Name" hint={nameProblem(path) || "in this folder or hub"}>
        <input
          className="well"
          aria-label="Name"
          value={path}
          spellCheck={false}
          onChange={(e) => setPath(e.target.value)}
          onKeyDown={(e) => e.key === "Enter" && void save()}
        />
      </SettingRow>
      <SettingRow label="Signals">
        <div className="save-results-checks">
          <label>
            <input type="checkbox" checked={every} onChange={(e) => setEvery(e.target.checked)} /> Every monitor (
            {everyText(monitors.length, run.results)})
          </label>
          {!every && (
            <div className="save-results-monitors" role="group" aria-label="Monitors">
              {monitors.map((m) => (
                <label key={m}>
                  <input
                    type="checkbox"
                    checked={picked.includes(m)}
                    onChange={(e) => setPicked(e.target.checked ? [...picked, m] : picked.filter((x) => x !== m))}
                  />{" "}
                  {m}
                </label>
              ))}
            </div>
          )}
          <label>
            <input type="checkbox" checked={parameters} onChange={(e) => setParameters(e.target.checked)} /> Variables
            and the station's props as parameters
          </label>
          {ask.range && (
            <label>
              <input type="checkbox" checked={only} onChange={(e) => setOnly(e.target.checked)} /> Only the visible
              range ({rangeText(ask.range)})
            </label>
          )}
        </div>
      </SettingRow>
      <SettingRow label="Carries">
        <span className="save-results-carries">
          {carriesText(fidelity, version)}
          {run.results?.guaranteed && <span className="pill ok">guaranteed</span>}
        </span>
      </SettingRow>
    </Dialog>
  );
}
