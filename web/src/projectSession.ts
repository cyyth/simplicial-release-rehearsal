// The project around the open file (#6, from legacy's projectSession.ts): whether it is saved, and the unsaved work kept
// as it happens and offered back after a reload. Opening, saving and the word before unsaved work is replaced (the kit's
// Unsaved) are the page's (App.tsx, hubs.ts); they tell this what happened.
import { ago } from "@paperboatlab/ui";
import { useEffect, useMemo, useRef, useState } from "react";
import type { StationFlow } from "./protocol.ts";
import { clearAutosave, loadAutosave, saveAutosave, type Stored } from "./project.ts";

/** A question before something is replaced, and its answers; the last is the safe one (Esc). `looked`: where it looked (E1). */
export type Notice = {
  title: string;
  text: string[];
  looked?: [string, string][];
  actions: { label: string; primary?: boolean; run?: () => void }[];
};

/** How long an opened project's parts stay unchanged before it counts as settled: its own renders take a few ms, an
 *  edit by hand comes later. */
const SETTLED_MS = 60;

export function useProject(
  /** The station's name (hello.engine): unsaved work is kept per station. */
  engine: string,
  /** The project as the page holds it now, and what it is made of (it is taken again when one changes). */
  snapshot: () => StationFlow,
  parts: unknown[],
  /** The open file's name, for the restore offer. */
  name: string,
  /** Put back unsaved work from before a reload. */
  restore: (s: Stored) => void,
  draft: (baseline: StationFlow, view: StationFlow) => StationFlow,
  live = false,
) {
  const view = useMemo(snapshot, parts);
  const key = useMemo(() => JSON.stringify(view), [view]);
  const latest = useRef(key);
  latest.current = key;
  const [baseline, setBaseline] = useState<string | null>(null);
  const savedView = useMemo(() => (baseline ? (JSON.parse(baseline) as StationFlow) : null), [baseline]);
  const [opening, setOpening] = useState(false);
  const [changed, setChanged] = useState(false);
  const [notice, setNotice] = useState<Notice | null>(null);
  const checked = useRef("");
  // Until a receipt arrives either the previous or the submitted view
  // could be on disk. Undo can return to the former while the POST waits.
  const [submitted, setSubmitted] = useState<string | null>(null);
  const [uncertain, setUncertain] = useState(false);
  const pendingWrite = submitted !== null || uncertain;
  const dirty =
    changed || uncertain || (baseline !== null && key !== baseline) || (submitted !== null && key !== submitted);
  // A file can be closed and reopened at the same path while a POST waits.
  // Never reuse its save ticket, even if its contents also happen to match.
  const owner = useRef({ writing: false });
  const session = owner.current;
  function reset() {
    owner.current = { writing: false };
    setSubmitted(null);
    setUncertain(false);
    setBaseline(null);
  }
  function opened(changed = false) {
    reset();
    setChanged(changed);
    setOpening(true);
    checked.current = engine;
  }
  useEffect(() => {
    reset();
    setChanged(false);
    setOpening(false);
  }, [engine]);
  useEffect(() => {
    if (!engine || baseline !== null) return;
    // Wait for the loaded canvas, linked blocks and wires to settle.
    const t = window.setTimeout(
      () => {
        setBaseline(key);
        setOpening(false);
      },
      opening ? SETTLED_MS : 500,
    );
    return () => window.clearTimeout(t);
  }, [engine, key, baseline, opening]);

  // Unsaved work is kept as it happens. Check for an older recovery copy
  // before clearing anything on first load, including the render that offers it.
  useEffect(() => {
    if (!savedView || live || checked.current !== engine || notice) return;
    if (!dirty) return void clearAutosave(engine);
    let project = view;
    try {
      project = draft(savedView, view);
    } catch {
      // Even if the file can't safely represent this edit, keep the editor view.
    }
    saveAutosave(engine, { name, savedAt: Date.now(), project, pendingWrite: pendingWrite || undefined });
  }, [key, dirty, live, savedView, pendingWrite]);

  // After a reload: the work this station had unsaved, offered back once the starter has settled.
  useEffect(() => {
    if (baseline === null || checked.current === engine) return;
    checked.current = engine;
    const s = loadAutosave(engine);
    if (!s || (!s.pendingWrite && JSON.stringify(s.project) === baseline)) return void clearAutosave(engine);
    setNotice({
      title: "Restore your last session?",
      text: [`“${s.name}” had changes that weren't saved (${ago(s.savedAt, Date.now())}).`],
      actions: [
        {
          label: "Restore",
          primary: true,
          run: () => {
            opened(true);
            restore(s);
          },
        },
        { label: "Discard", run: () => clearAutosave(engine) },
        { label: "Not now" },
      ],
    });
  }, [baseline, engine]); // eslint-disable-line react-hooks/exhaustive-deps -- once per station

  return {
    dirty,
    view,
    baseline: savedView,
    changed,
    canJoin: () => !session.writing && owner.current === session && !dirty && baseline === latest.current,
    notice,
    close: () => setNotice(null),
    /** Ask something of the page's own (E1, E5). */
    tell: setNotice,
    opened,
    discard() {
      if (!live) clearAutosave(engine);
      opened();
    },
    beginSave() {
      if (owner.current !== session) throw new Error("Another flow is open.");
      if (session.writing) throw new Error("A save is already in progress.");
      session.writing = true;
      setSubmitted(key);
      return {
        current: () => owner.current === session,
        finish: (unconfirmed: boolean) => {
          session.writing = false;
          if (owner.current !== session) return;
          setSubmitted(null);
          if (unconfirmed) setUncertain(true);
        },
      };
    },
    // The closure belongs to the render submitted to the writer. Newer
    // edits stay dirty and keep their recovery copy until their own Save.
    saved() {
      setBaseline(key);
      setUncertain(false);
      setOpening(false);
      setChanged(false);
      if (key !== latest.current) return false;
      clearAutosave(engine);
      return true;
    },
  };
}
