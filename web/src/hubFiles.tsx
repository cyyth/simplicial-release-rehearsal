// The hub's files and its other apps (paperboat-ui#129): the well's Files key opens the kit's flyout over the bay
// (Simplicial has no Files panel), and Switch app… (Alt A) this workspace's apps and recent files. A flow or a station
// opens here; another app's file in that app. Make a package from these… (#282) takes the files chosen in the flyout.
import { HelpScope, type useToasts } from "@paperboatlab/ui";
import type { FileEntry, FilePerson } from "@paperboatlab/ui/files";
import {
  AppSwitcher,
  baseName,
  HubFiles,
  openInApp as openPage,
  switchItems,
  type AppEntry,
  type SharedSettings,
  type RecentEntry,
} from "@paperboatlab/ui/workspace";
import { useFilePreview } from "@paperboatlab/ui/preview";
import { useEffect, useState } from "react";
import { HELP, toast } from "./docs.ts";
import {
  GUEST,
  listApps,
  listHub,
  listSessions,
  openInApp,
  readPreview,
  rootOf,
  TYPES,
  type Root,
  type Served,
} from "./hubs.ts";
import { makeItem } from "./make.ts";
import type { MessageId, Values } from "./messages.ts";
import { useWorkflow } from "./state/page.tsx";

/** `ws`, `recent`: the workspace and the recent list; `mode`: how another app opens (a morph or a window, the setting);
 *  `guard`, `settled`: unsaved work first; `openIn`: open a flow or a station here; `example`: the window is an
 *  example's; `active`: the file open here; `notes`, `failed`: say it, or an error, as a toast. */
export function useHubFiles({
  sharedView,
  people,
  ws,
  recent,
  shared,
  guard,
  settled,
  openIn,
  example,
  active,
  notes,
  failed,
}: {
  sharedView?: import("@paperboatlab/ui/workspace").SharedHub;
  people: Readonly<Record<string, readonly FilePerson[]>>;
  ws: Served["workspace"];
  recent: RecentEntry[];
  shared: SharedSettings;
  guard: (then: () => void) => void;
  settled: () => Promise<boolean>;
  openIn: (root: Root, path: string) => Promise<unknown>;
  example: boolean;
  active: string | undefined;
  notes: ReturnType<typeof useToasts>;
  failed: (id: MessageId, err: unknown, params?: Values) => void;
}) {
  const { switcher, setSwitcher, setMaking } = useWorkflow();
  const [fly, setFly] = useState(false);
  // Make a package from these… (#282): the files chosen in Show files (Shift or Ctrl click), and the dialog's files
  const [chosenFiles, setChosenFiles] = useState<string[]>([]);
  useEffect(() => {
    if (fly) setChosenFiles([]);
  }, [fly]); // the tree opens with nothing chosen
  const [apps, setApps] = useState<AppEntry[]>([]);
  useEffect(() => {
    void listApps().then(setApps);
  }, []);
  const root = rootOf(ws);
  const preview = useFilePreview({
    apps,
    self: "simplicial",
    settings: shared,
    openIn: (app, path) => openInApp(root!, app, path),
    read: (path, signal) => readPreview(root!, path, signal),
    here: (path) => {
      if (root && TYPES.some((t) => path.toLowerCase().endsWith(`.${t}`))) guard(() => void openIn(root, path));
      else notes.show(toast("simplicial.msg.no-app-opens", { name: baseName(path) }));
    },
    before: settled,
    failed: (e, p) => failed("simplicial.msg.not-opened", e, { name: baseName(p) }),
  });
  const openHubFile = (p: string, how?: { explicit?: boolean }) => {
    const url = sharedView?.destination(p);
    if (url) {
      guard(() => location.assign(url));
      return false;
    }
    return !!root && preview.open(p, how);
  };
  const makeFrom = (paths: string[]) => {
    setFly(false);
    setMaking(paths);
  };
  /** Show files' menu: Open on a file, and Make a package from these… with the chosen files (else the one pressed). */
  const filesMenu = (entry?: FileEntry, chosen: FileEntry[] = []) => {
    const paths = chosen.filter((e) => e.kind === "file").map((e) => e.path);
    return [
      ...(entry?.kind === "file"
        ? [
            {
              id: "open",
              label: "Open",
              run: () => {
                if (!openHubFile(entry.path)) setFly(false);
              },
            },
            "-" as const,
          ]
        : []),
      makeItem(paths, () => makeFrom(paths)),
    ];
  };
  const appLabels = sharedView?.labels ?? Object.fromEntries(apps.map((a) => [a.name, a.label]));
  return {
    /** The flyout is open. */
    fly,
    openHubFile,
    previewWindow: preview.window,
    /** The well's Files key. */
    showFiles: () => setFly((o) => !o),
    /** Switch app… (Alt A). */
    openSwitcher: () => {
      if (sharedView) return setSwitcher(sharedView.targets);
      if (ws) void listSessions().then((s) => setSwitcher(switchItems(s, recent, ws.root, "simplicial")));
    },
    chosenFiles,
    makeFrom,
    appLabels,
    /** The flyout over the bay, while a folder or hub is open. */
    flyout: ws && (
      <HubFiles
        people={people}
        open={fly}
        onClose={() => setFly(false)}
        trigger={GUEST ? ".ws-well" : undefined}
        name={ws.name}
        keep={ws.hub ?? ws.root}
        load={() => listHub(rootOf(ws)!)}
        active={active}
        onOpen={openHubFile}
        menu={filesMenu}
        onSelect={(c) => setChosenFiles(c.filter((e) => e.kind === "file").map((e) => e.path))}
      />
    ),
    /** Switch app…'s dialog, while it is open. */
    switcherDialog: switcher && (
      <HelpScope id={HELP["app-switcher"]}>
        <AppSwitcher
          items={switcher}
          example={example}
          labels={appLabels}
          onClose={() => setSwitcher(null)}
          onFile={(p, how) => {
            setSwitcher(null);
            openHubFile(p, how);
          }}
          onApp={(it) => {
            setSwitcher(null);
            if (sharedView) return guard(() => location.assign(it.url));
            void openPage(
              { app: it.app, label: appLabels[it.app] ?? it.app, file: it.file },
              async () => ({ url: it.url }),
              { mode: shared.open, before: settled, path: "" },
            ).catch((e) => failed("simplicial.msg.switch-failed", e, { app: appLabels[it.app] ?? it.app }));
          }}
        />
      </HelpScope>
    ),
  };
}
