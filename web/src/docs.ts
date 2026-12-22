// Simplicial's help ids and its way into the docs (paperboat-ui docs/export.md): every panel, page and dialog has a
// stable id; F1 with the focus in one opens its page in the docs' Interface reference, else Simplicial's docs, and a
// message's Learn more its entry in Messages, both at the docs of the version running (`next` for a build that isn't
// a release: __DOCS__, web/scripts/build.ts). `npm run docs:export` writes INTERFACE and the catalogue
// (messages.ts) to docs/export/help-ids.json.
import { appDocs } from "@paperboatlab/ui";
import type { HelpEntry } from "@paperboatlab/ui/export";
import { MESSAGES } from "./messages.ts";

declare const __DOCS__: string; // web/scripts/build.ts: a release's version, else "next"

/** The app's name in the docs' URLs. */
export const APP = "simplicial";

/** Every panel, page and dialog, by its help id, in window order: the Start page, the window's panels (the Station,
 *  the Flow, the Board, Variables, the run's notch, the notices over them), then the dialogs. `HELP.<name>` is what
 *  the page uses. */
export const INTERFACE = [
  { id: "simplicial.page.start", kind: "page", title: "Start (the station, its flows, Open and Recent)" },
  { id: "simplicial.panel.pages", kind: "panel", title: "Pages (the rail: Station, Flow, Board)" },
  { id: "simplicial.panel.station", kind: "panel", title: "Station" },
  { id: "simplicial.panel.flow", kind: "panel", title: "Flow" },
  { id: "simplicial.panel.board", kind: "panel", title: "Board" },
  { id: "simplicial.panel.variables", kind: "panel", title: "Variables" },
  { id: "simplicial.panel.run-controls", kind: "panel", title: "Run controls (the notch)" },
  { id: "simplicial.panel.example-banner", kind: "panel", title: "Example banner" },
  { id: "simplicial.panel.needs", kind: "panel", title: "A subsystem's toolkits" },
  { id: "simplicial.dialog.search", kind: "dialog", title: "Command search (Ctrl K)" },
  { id: "simplicial.dialog.settings", kind: "dialog", title: "Settings" },
  { id: "simplicial.dialog.about", kind: "dialog", title: "About Simplicial" },
  { id: "simplicial.dialog.console", kind: "dialog", title: "Console" },
  { id: "simplicial.dialog.choose-station", kind: "dialog", title: "Choose a station" },
  { id: "simplicial.dialog.toolkits", kind: "dialog", title: "Toolkits" },
  { id: "simplicial.dialog.run-settings", kind: "dialog", title: "Run settings" },
  { id: "simplicial.dialog.block-library", kind: "dialog", title: "Block library" },
  { id: "simplicial.dialog.mask", kind: "dialog", title: "A subsystem's parameters (its mask)" },
  { id: "simplicial.dialog.open", kind: "dialog", title: "Open a flow or a station" },
  { id: "simplicial.dialog.open-from-hub", kind: "dialog", title: "Open from the hub" },
  { id: "simplicial.dialog.save-to-hub", kind: "dialog", title: "Save as, in the hub" },
  { id: "simplicial.dialog.import-flow", kind: "dialog", title: "Import a flow into the hub" },
  { id: "simplicial.dialog.open-subsystem", kind: "dialog", title: "Place or locate a subsystem file" },
  { id: "simplicial.dialog.find-station", kind: "dialog", title: "Find the station" },
  { id: "simplicial.dialog.connect-hub", kind: "dialog", title: "Connect to a hub" },
  { id: "simplicial.dialog.open-folder", kind: "dialog", title: "Open folder" },
  { id: "simplicial.dialog.open-file", kind: "dialog", title: "Open a local file" },
  { id: "simplicial.dialog.choose-folder", kind: "dialog", title: "Choose a folder" },
  { id: "simplicial.dialog.copy-example", kind: "dialog", title: "Copy the example to a folder" },
  { id: "simplicial.dialog.example-offer", kind: "dialog", title: "Open an example of a package you don't have" },
  { id: "simplicial.dialog.make-package", kind: "dialog", title: "Make a package" },
  { id: "simplicial.dialog.app-switcher", kind: "dialog", title: "Switch app" },
  { id: "simplicial.dialog.unsaved", kind: "dialog", title: "Save changes?" },
  { id: "simplicial.dialog.flow-station", kind: "dialog", title: "A flow and its station" },
  { id: "simplicial.dialog.review", kind: "dialog", title: "Changes that don't fit the station" },
  { id: "simplicial.dialog.server-gone", kind: "dialog", title: "Simplicial stopped" },
] as const satisfies readonly HelpEntry[];

/** What F1 does, for its entry in Settings › Shortcuts and keys.json. */
export const F1_DOES = "On a panel or dialog: its page in the Interface reference. Elsewhere: Simplicial's docs";

const docs = appDocs({
  app: APP,
  version: typeof __DOCS__ === "string" ? __DOCS__ : undefined,
  ids: INTERFACE,
  messages: MESSAGES,
});

/** The ids by name (`HELP.flow`), the docs at this version (a release's own, else "next": __DOCS__, the kit's
 *  docsVersion in web/scripts/build.ts), a catalogue message as a toast with Learn more (`toast`; `news` for one said
 *  elsewhere; `failed`, which keeps the engine's message when the error names one): the kit's appDocs. */
export const { HELP, docsAt, docsUrl, toast, news, failed, openDocs } = docs;

/** Simplicial's docs, their first page, at this version. */
export const DOCS_HOME = docs.home();

/** A message the engine sent (its id and its words), as a toast with Learn more; an id the catalogue doesn't have
 *  (an older or newer engine) is the words alone. */
export const engineSaid = docs.heard;

/** The window's F1 (a keydown listener): the docs' page of the panel or dialog with the focus (its help id, the kit's
 *  helpAtFocus); with nothing that has one focused, Simplicial's docs. */
export const f1Key = docs.f1Key(openDocs);
