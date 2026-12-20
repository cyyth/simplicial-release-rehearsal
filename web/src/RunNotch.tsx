// The run notch (simplicial#204): the run player in the bay's bottom edge, on the kit's Notch, so the pages keep their
// full height. At rest, the run as its key visual (runNotch.ts `peekOf`): a glyph or a ring, a grabber that fills, the
// time. Open (hover, focus or its key, Ctrl . or Run › Run controls, or a run's start): Run or Stop, the replay's play key, the run's
// one line (progress while it runs, the replay's timeline after: ReplayBar.tsx), the speed, the fidelity (it opens Run
// settings) and ⋯ (the next run's length and ∞, loop, Run settings…). It never covers the Flow's canvas tools; the
// minimap steps aside when there is no room.
import { useEffect, useRef, useState, type Ref } from "react";
import {
  describe,
  Key,
  Notch,
  NotchChip,
  NotchError,
  NotchSep,
  NotchTime,
  Popover,
  Select,
  type NotchAvoid,
  type NotchHandle,
} from "@paperboatlab/ui";
import type { RunState } from "./engine.ts";
import type { RunSettings } from "./protocol.ts";
import { REPLAY_SPEEDS, type Playback, type ReplayState } from "./replay.ts";
import { digitsOf, RunLine, type ReplayControls } from "./ReplayBar.tsx";
import { SPEEDS } from "./RunSettingsDialog.tsx";
import { lengthText, parseLength } from "./runLength.ts";
import { failureShown, fidelity, peekOf } from "./runNotch.ts";
import { changed } from "./runSettings.ts";
import { HELP } from "./docs.ts";

// Lookout's drawers folded to their slim bars in the bay (by hand, or for want of room: the kit's usePanelFit) reach
// its foot: the notch fits between them
const AVOID: NotchAvoid[] = [
  ".hub-fly",
  ".pg-flow .canvas-tools",
  { selector: ".pg-flow .react-flow__panel.bottom.right", yieldTo: true },
  ".pg-station > .panel.side.hidden",
  ".pg-flow > .panel.side.hidden",
];
/** What a narrow room drops, in turn (the kit's Notch `drops`, app.css), once the run's line has given what it can (it
 *  shrinks from 140 to 64 px, #299): the fidelity (Run settings is under ⋯ too); then the time's length and the keys'
 *  words; then the time and the speed (under ⋯). */
const DROPS = ["fidelity", "short", "tight"];

type Next = { defaults: RunSettings; value: RunSettings; onChange: (v: RunSettings) => void };
/** Only what changed from the station's defaults goes with the run. */
const setter =
  ({ defaults, value, onChange }: Next) =>
  (change: RunSettings) =>
    onChange(changed({ ...value, ...change }, defaults));

/**
 * How long the next run goes (legacy RunOptions): the station's default until changed; ∞ (0 s) runs until cancelled.
 * `speed`: how fast too, here, when the player's own speed is the replay's.
 */
function RunLength(p: Next & { speed?: boolean }) {
  const duration = p.value.duration ?? p.defaults.duration ?? 10;
  const [draft, setDraft] = useState(lengthText(duration));
  useEffect(() => setDraft(lengthText(duration)), [duration]);
  const finite = useRef(duration || p.defaults.duration || 10); // what ∞ goes back to
  if (duration > 0) finite.current = duration;
  const set = setter(p);
  const commit = () => {
    const d = parseLength(draft);
    if (d !== undefined) set({ duration: d });
    else setDraft(lengthText(duration));
  };
  return (
    <span
      className="run-options"
      title="The next run's length and speed (the station's defaults until changed; ∞ runs until cancelled)"
    >
      for
      <input
        aria-label="Run length, s (∞: until cancelled)"
        value={draft}
        size={4}
        onChange={(e) => setDraft(e.target.value)}
        onBlur={commit}
        onKeyDown={(e) => e.key === "Enter" && commit()}
      />
      s
      <Key
        size="sm"
        kind="quiet"
        className="run-forever"
        aria-pressed={duration === 0}
        aria-label="Run until cancelled"
        title={duration === 0 ? `Back to ${finite.current} s` : "Run until cancelled (∞)"}
        onClick={() => set({ duration: duration === 0 ? finite.current : 0 })}
      >
        ∞
      </Key>
      {p.speed && (
        <>
          <label>at</label>
          <RunSpeed defaults={p.defaults} value={p.value} onChange={p.onChange} />
        </>
      )}
    </span>
  );
}

/** How fast the next run goes; during a run it changes the run at once. */
function RunSpeed(p: Next) {
  const speed = p.value.speed ?? p.defaults.speed ?? 0,
    set = setter(p);
  return (
    <Select
      label="Speed"
      value={speed}
      title="max: as fast as it can, then replay it; else times real time (1×: real time). During a run, it changes the run at once"
      onChange={(speed) => set({ speed })}
      options={SPEEDS.map((x) => ({ value: x, label: x === 0 ? "max" : `${x}×` }))}
    />
  );
}

/** A replay speed of the user's own (the speed Select's Custom…): 0.1× to 100×, ↑ ↓ 0.1, Shift 1. */
const CUSTOM_SPEED = { min: 0.1, max: 100, step: 0.1, unit: "×" };

export type RunNotchProps = Next & {
  run: RunState | null;
  running: boolean;
  /** Why the flow can't run, if it can't. */
  whyNot: string;
  onRun: () => void;
  onCancel: () => void;
  /** The station runs on a clock (length, speed and a replay); else it evaluates once. */
  clock: boolean;
  replay: ReplayState | null;
  playback: Playback;
  /** A finished clock run's span on the timeline, null without one. */
  span: [number, number] | null;
  controls: ReplayControls;
  /** Under ⋯ on the timeline: how much of the run the Station's replay keeps, once it thinned (`thinNote`, #289). */
  note?: string;
  /** Why the station runs natively, not from its module (hello.native, paperboat#392): a toolkit Paperboat's build image
   *  doesn't carry yet, named. A "native" chip says so; under ⋯, the line in full. */
  native?: string;
  /** What failed, in words: the run's host's reason (run.finished.error), else "pid1 failed", else the run's own
   *  error when no block failed it. */
  failed?: string;
  onSettings?: () => void;
  /** Save results… under ⋯ (simplicial#466): why it can't now ("" when it can). */
  saveResults?: { why: string; run: () => void };
  /** For Run › Run controls (Ctrl ., the page's registry): opens it with focus in, or closes it. */
  handle?: Ref<NotchHandle>;
};

export function RunNotch(p: RunNotchProps) {
  const duration = Number(p.value.duration ?? p.defaults.duration ?? 0);
  const timeline = !p.running && !!p.span && p.span[1] > p.span[0];
  const playing = !!p.replay?.playing;
  const [from, to] = p.replay ? [p.replay.from, p.replay.to] : timeline ? p.span! : [0, duration];
  const time = timeline
    ? (p.replay?.time ?? to)
    : p.running
      ? duration > 0
        ? p.run!.progress * duration
        : (p.run?.simTime ?? 0)
      : 0;
  const digits = timeline ? digitsOf(from, to) : 1;
  const peek = peekOf(p.run, duration, p.replay);
  const failed = !p.running && p.run?.status === "failed";
  const failure = failureShown(p.run, p.running, p.replay);
  const [more, setMore] = useState(false);
  const moreRef = useRef<HTMLSpanElement>(null);
  // What the notch avoids (the Flow's canvas tools) moves when the pages slide (Navigator's page, a mode's layout); the
  // kit measures again on the bay's resize, or when told (`pb:avoid`): told when a slide ends, its room is the page's
  // as it now is, not as it was mid-slide (#299)
  const stateRef = useRef<HTMLSpanElement>(null);
  useEffect(() => {
    const bay = stateRef.current?.closest<HTMLElement>(".bay");
    if (!bay) return;
    const slid = (e: TransitionEvent) => {
      if ((e.target as Element).matches?.(".pcol")) bay.dispatchEvent(new Event("pb:avoid"));
    };
    bay.addEventListener("transitionend", slid);
    return () => bay.removeEventListener("transitionend", slid);
  }, []);
  // ⋯ is the kit's Popover, over its key and ending at its right edge: the notch's content may scroll and would clip
  // it. It also takes the player's speed when the notch is too narrow to show it (app.css)
  const [speedInMore, setSpeedInMore] = useState(false);
  const toggleMore = () => {
    const inline = moreRef.current?.closest(".run-player")?.querySelector(".run-speed");
    if (!more) setSpeedInMore(!!inline && getComputedStyle(inline).display === "none");
    setMore(!more);
  };
  const status = p.running
    ? p.run?.waiting
      ? "queued"
      : "running"
    : failed
      ? (p.failed ?? "failed")
      : (p.run?.status ?? "");
  // the player's speed: the replay's once one is on the timeline, else the run's (in a narrow notch, under ⋯)
  const speed = timeline ? (
    <Select
      label="Replay speed"
      title="Replay speed, times real time"
      value={p.playback.speed}
      onChange={p.controls.speed}
      options={REPLAY_SPEEDS.map((x) => ({ value: x, label: `${x}×` }))}
      custom={CUSTOM_SPEED}
    />
  ) : (
    p.clock && <RunSpeed defaults={p.defaults} value={p.value} onChange={p.onChange} />
  );
  return (
    <>
      <span
        ref={stateRef}
        className={`vh run-state run-status${p.run ? ` status-${p.run.status}` : ""}`}
        data-status={p.run?.status ?? ""}
        aria-live="polite"
        aria-atomic="true"
      >
        {status}
      </span>
      <Notch
        help={HELP["run-controls"]}
        label="Run controls"
        shortcut={null}
        keys="Ctrl ."
        handle={p.handle}
        openOn={p.run?.id}
        avoid={AVOID}
        peek={peek}
        drops={DROPS}
      >
        {/* Esc closes the notch while it is open (the kit handles it); only a closed notch leaves Esc to stop a run */}
        <span className="run-player" data-own-keys>
          {p.running ? (
            <Key
              kind="primary"
              icon="debug-stop"
              aria-label={p.run?.waiting ? "Cancel queued run" : "Stop"}
              title={p.run?.waiting ? "Cancel queued run (Esc)" : "Stop the run (Esc)"}
              onClick={p.onCancel}
            >
              <span className="run-word">{p.run?.waiting ? "Queued · Cancel" : "Stop"}</span>
            </Key>
          ) : (
            <Key
              kind="primary"
              icon="play"
              aria-label="Run"
              disabled={!!p.whyNot}
              title={p.whyNot || `Run (${describe("Ctrl R")})`}
              onClick={p.onRun}
            >
              <span className="run-word">Run</span>
            </Key>
          )}
          {timeline && (
            <Key
              kind="quiet"
              round
              icon={playing ? "debug-pause" : "play"}
              label={playing ? "Pause the replay" : "Replay the run"}
              onClick={() => p.controls.play(!playing)}
            />
          )}
          {/* Pause and Step for a run in progress go here once paperboat/0 has run.pause and run.step (simplicial#204) */}
          <NotchSep />
          {failure ? (
            <NotchError title={p.failed}>{p.failed ?? "failed"}</NotchError>
          ) : (
            <>
              <NotchTime
                className="run-time"
                value={time.toFixed(digits)}
                unit={`/ ${duration > 0 || timeline ? `${+to.toFixed(digits)} s` : "∞"}`}
              />
              <RunLine from={from} to={to} time={time} playing={playing} controls={timeline ? p.controls : undefined} />
            </>
          )}
          <span className="run-speed">{speed}</span>
          <NotchSep className="before-fidelity" />
          {p.native && (
            <NotchChip className="run-native" title={p.native} onClick={toggleMore}>
              native
            </NotchChip>
          )}
          <NotchChip
            className="run-fidelity"
            disabled={!p.onSettings}
            title="Run settings: the solver and the clock step"
            onClick={p.onSettings}
          >
            {fidelity(p.value, p.defaults)}
          </NotchChip>
          <span ref={moreRef} className="run-more">
            <Key
              kind="quiet"
              round
              icon="kebab-vertical"
              label="More: the run's length, loop, run settings, save results"
              aria-expanded={more}
              onClick={toggleMore}
            />
            {more && (
              <Popover
                anchor={moreRef}
                label="More"
                side="above"
                align="end"
                gap={12}
                className="run-more-pop"
                onClose={() => setMore(false)}
              >
                {speedInMore && speed}
                {p.clock && <RunLength defaults={p.defaults} value={p.value} onChange={p.onChange} speed={timeline} />}
                {timeline && (
                  <Key
                    size="sm"
                    kind="quiet"
                    className="run-loop"
                    icon="debug-restart"
                    aria-pressed={p.playback.loop}
                    onClick={() => p.controls.loop(!p.playback.loop)}
                  >
                    Loop the replay
                  </Key>
                )}
                {p.onSettings && (
                  <Key
                    size="sm"
                    kind="quiet"
                    onClick={() => {
                      setMore(false);
                      p.onSettings!();
                    }}
                  >
                    Run settings…
                  </Key>
                )}
                {p.saveResults && (
                  <span
                    title={
                      p.saveResults.why || `The run's results, every sample, as a .pbr (${describe("Ctrl Alt S")})`
                    }
                  >
                    <Key
                      size="sm"
                      kind="quiet"
                      className="run-save-results"
                      disabled={!!p.saveResults.why}
                      onClick={() => {
                        setMore(false);
                        p.saveResults!.run();
                      }}
                    >
                      Save results…
                    </Key>
                  </span>
                )}
                {timeline && p.note && <p className="run-note">{p.note}</p>}
                {p.native && <p className="run-note run-native-note">{p.native}</p>}
              </Popover>
            )}
          </span>
        </span>
      </Notch>
    </>
  );
}
