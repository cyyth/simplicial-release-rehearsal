// The workflow's dialogs, each shown while it holds what it asks for: the pickers over a hub (`filePick`), Open's asks
// (`ask`) and the types Open file… offers, the unsaved work before a flow or the workspace goes, a folder typed in a
// browser, Make a package, and Switch app. Pure; web/test/workflowState.test.ts runs it.
import type { SwitchItem } from "@paperboatlab/ui/workspace";
import { TYPES } from "../hubs.ts";

/** Our picker over the hub: Open file…, Save as…, Import a flow…, Find the station…, Place a subsystem file…. */
export type FilePick = "open" | "save" | "import" | "find" | "pss";
/** Open's dialogs: Open asks, Connect to a hub (then Open), a typed folder or file in a browser, Copy to. */
export type AskFor = "open" | "connect" | "connect-open" | "folder" | "file" | "copy-to";
/** The page asks before the open work goes: what is closing, and what follows. */
export type UnsavedAsk = { closing?: string; proceed: () => void; cancel?: () => void };

/** Wait for the unsaved-work question before leaving; cancellation keeps the caller in place. */
export function settleUnsaved(dirty: boolean, ask: (unsaved: UnsavedAsk) => void): Promise<boolean> {
  if (!dirty) return Promise.resolve(true);
  return new Promise((ok) => ask({ proceed: () => ok(true), cancel: () => ok(false) }));
}
/** A folder asked for by typing it (a browser has no folder dialog), and what waits on it. */
export type FolderAsk = { title: string; done: (path: string | null) => void };

export type WorkflowView = {
  filePick: FilePick | null;
  ask: AskFor | null;
  /** What Open file… offers: flows and stations, or (the station picker's) stations. */
  openTypes: readonly string[];
  unsaved: UnsavedAsk | null;
  askFolder: FolderAsk | null;
  /** Make a package from these files. */
  making: string[] | null;
  /** Switch app (Alt A): this workspace's apps and recent files. */
  switcher: SwitchItem[] | null;
};

/** One action per dialog: shown with what it holds, or shut with null. */
export type WorkflowAction = {
  [K in keyof WorkflowView]: { type: "workflow/show"; dialog: K; holds: WorkflowView[K] };
}[keyof WorkflowView];

export const NO_WORKFLOW: WorkflowView = {
  filePick: null,
  ask: null,
  openTypes: TYPES,
  unsaved: null,
  askFolder: null,
  making: null,
  switcher: null,
};

export function workflowReducer(s: WorkflowView, a: WorkflowAction): WorkflowView {
  return s[a.dialog] === a.holds ? s : { ...s, [a.dialog]: a.holds };
}

/** Each dialog's setter, as the code that opens and shuts it calls it. */
export const workflowSetters = (dispatch: (a: WorkflowAction) => void) => {
  const show =
    <K extends keyof WorkflowView>(dialog: K) =>
    (holds: WorkflowView[K]) =>
      dispatch({ type: "workflow/show", dialog, holds } as WorkflowAction);
  return {
    setFilePick: show("filePick"),
    setAsk: show("ask"),
    setOpenTypes: show("openTypes"),
    setUnsaved: show("unsaved"),
    setAskFolder: show("askFolder"),
    setMaking: show("making"),
    setSwitcher: show("switcher"),
  };
};
