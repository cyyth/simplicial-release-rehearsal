// The workspace and its files (plans/2026-11-26_11-05_one_file_workflow.md): a folder on this computer or a hub
// (paperboat#16), what the page's server works in, switched at runtime (/__paperboat/workspace). The hubs come from
// `paperboat hub list --json` (Malachite's command: no Malachite, no hub); a workspace's tree and its .psf files from
// /__paperboat/hub/files and /hub/file, by `hub=<id>` or `folder=<absolute path>` (engine/core/src/web/hub_routes.cpp). The
// store every Paperboat app shares (recent.json, settings.json under $PAPERBOAT_HOME) is read and written there too.
import {
  serverFetch,
  type AppEntry,
  type AppSession,
  type RecentStore,
  type SettingsIO,
  type Workspace,
} from "@paperboatlab/ui/workspace";
import type { FileEntry } from "@paperboatlab/ui/files";
import { PLACE_NAMES, type Hub, type HubPlace } from "@paperboatlab/ui/hub";
import type { Example } from "@paperboatlab/ui";
import type { StationFlow, StationFlow0, SubsystemFile } from "./protocol.ts";
import { parsePss } from "./flow/pss.ts";
import { parseFlow } from "./project.ts";
import type { NeedCheck } from "@paperboatlab/ui/packages";
import type { Need } from "./needs.ts";
import type { MakeDry as Dry } from "@paperboatlab/ui/packages";
import type { ShelfPss } from "./flow/librarySearch.ts";
import { docsUrl } from "./docs.ts";
import { messageSpec } from "./messages.ts";
import type { PresenceResponse } from "./presence.ts";
import { parseStartedStation, sharedStationStartUrl, type StartedStation } from "./stationRouting.ts";

export { parseFlow };

/** Shared-hub gateway context injected on <html> by page_server.cpp (paperboat#724). */
const docData = typeof document !== "undefined" ? document.documentElement.dataset : undefined;
export const GUEST = docData?.guest === "1";
export const APP_BASE = (docData?.base ?? "").replace(/\/+$/, "");
export const HUB_BASE = (docData?.hubBase ?? "").replace(/\/+$/, "");
export const appUrl = (path: string) => `${APP_BASE}${path}`;

/** What File › Open shows: flows and stations. Save as writes the first. */
export const TYPES = ["psf", "pst"] as const;
/** Where files are read and written: a hub (its id) or a folder on this computer (its absolute path). */
export type Root = { hub: string; folder?: undefined } | { folder: string; hub?: undefined };
/** The file open now: a path in its hub or folder, or only a name (a download: it has no place to save back to). */
export type OpenedFile = { hub?: string; folder?: string; path: string };
/** A workspace's or a file's root; none for a download. */
export const rootOf = (
  w: { kind?: string; hub?: string; folder?: string; root?: string } | null | undefined,
): Root | undefined =>
  !w
    ? undefined
    : w.hub
      ? { hub: w.hub }
      : w.folder
        ? { folder: w.folder }
        : w.kind === "folder" && w.root
          ? { folder: w.root }
          : undefined;
const key = (r: Root) => r.hub ?? `folder:${r.folder}`;

/** One hub as the page's server lists it. */
export type ServedHub = {
  id: string;
  name: string;
  place?: string;
  path: string;
  /** The folder can't be used as a hub; with `notHub` or `problem` it is there (as `paperboat hub list --json` says). */
  missing?: boolean;
  /** The folder is there and has no `.paperboat/hub.toml`. */
  notHub?: boolean;
  /** The hub's `hub.toml` can't be read: why. */
  problem?: string;
  conflicts?: number;
  psf?: number;
  pst?: number;
};

const many = (n: number, one: string) => `${n} ${one}${n === 1 ? "" : "s"}`;

/** What a hub holds of Simplicial's: "3 flows · 1 station", or "no flows or stations". */
export function holds(psf = 0, pst = 0): string {
  return psf || pst
    ? [psf && many(psf, "flow"), pst && many(pst, "station")].filter(Boolean).join(" · ")
    : "no flows or stations";
}

export const toHub = (h: ServedHub): Hub => ({
  id: h.id,
  name: h.name,
  path: h.path,
  place: h.place && h.place in PLACE_NAMES ? (h.place as HubPlace) : "local",
  ...(h.missing ? { missing: true } : { holds: holds(h.psf, h.pst) }),
  ...(h.notHub ? { notHub: true } : {}),
  ...(h.problem ? { problem: h.problem } : {}),
  ...(h.conflicts ? { conflicts: h.conflicts } : {}),
});

/** A station as a hub entry names it: a .pst's or station folder's station.toml, a .psf's header. */
export type EntryStation = { name: string; sha256?: string; version?: string; path?: string };
/** A row as the server gives it: a .pst's `station`, a .psf's `station`, its `parent` (the path of its .pst; null: its
 *  station is found nowhere) and `warn` (why), which the kit's picker reads (`byParent`); a file's `mtime`, when it was
 *  last written (seconds since 1970), which the station page orders a station's flows by. */
export type Row = {
  path: string;
  kind: "file" | "folder";
  station?: EntryStation;
  parent?: string | null;
  warn?: string;
  mtime?: number;
};
export type HubEntry = FileEntry & { station?: EntryStation; mtime?: number };

/** The server's rows (in tree order) as the kit's FileTree takes them, the station fields kept, a .pst's version its badge. */
export const toEntries = (rows: readonly Row[]): HubEntry[] =>
  rows.map(({ path, kind, ...rest }) => ({
    path,
    kind,
    name: path.slice(path.lastIndexOf("/") + 1),
    depth: path.split("/").length - 1,
    ...rest,
    ...(path.endsWith(".pst") && rest.station?.version ? { badge: rest.station.version } : {}), // a station's version beside it
  }));

/** The file's name in the bar and Save as: "a/b/pendulum.psf" → "pendulum". */
export const stem = (path: string) => path.slice(path.lastIndexOf("/") + 1).replace(/\.psf$/i, "");

/** What the page asks of its own server: that server only (the kit's serverFetch). One that took its port after it
 *  stopped (another session's, another Paperboat home's) is asked nothing, and the window says so (ServerGone, #395). */
// Shared servers may be temporarily unreachable. Keep the kit's server ID guard, but
// use a logical key so a network outage doesn't trigger the local port shutdown probe.
export const PAGE_SERVER = GUEST ? `hub:${APP_BASE}` : "/";
const served = (url: string, init?: RequestInit) =>
  serverFetch(appUrl(url), { cache: "no-store", ...init }, PAGE_SERVER);

/** A refusal of the engine's as an Error: its words, and its message's id (X-Paperboat-Msg, web/http.cpp's refuse) with
 *  Learn more on its page, which the toast that says it (docs.ts failed) takes. */
export async function refusal(r: Response): Promise<Error & { msg?: string; help?: string }> {
  const e: Error & { msg?: string; help?: string } = new Error((await r.text()).trim() || `${r.status}`);
  const id = r.headers.get("x-paperboat-msg");
  if (id && messageSpec(id)) Object.assign(e, { msg: id, help: docsUrl(id) });
  return e;
}

async function ask(url: string, init?: RequestInit): Promise<Response> {
  const r = await served(url, init);
  if (!r.ok) throw await refusal(r);
  return r;
}
const q = (r: Root, path?: string) =>
  `?${new URLSearchParams({ ...(r.hub ? { hub: r.hub } : { folder: r.folder! }), ...(path === undefined ? {} : { path }) })}`;
const page = (body?: unknown): RequestInit => ({
  method: "POST",
  headers: { "Content-Type": "application/json", "X-Paperboat-Page": "1" },
  ...(body === undefined ? {} : { body: JSON.stringify(body) }),
});

/** The hubs this machine knows; none without Malachite, for shared-hub guests, or when the page has no server. */
export async function listHubs(): Promise<Hub[]> {
  if (GUEST) return [];
  try {
    const list = (await (await ask("/__paperboat/hubs")).json()) as ServedHub[];
    return Array.isArray(list) ? list.map(toHub) : [];
  } catch {
    return [];
  }
}

/** The rows by root and path, as last listed: what a picked .pst is. */
const listed = new Map<string, HubEntry>();
export const listedAt = (r: Root, path: string) => listed.get(`${key(r)}:${path}`);
export const listHub = async (r: Root): Promise<HubEntry[]> => {
  const rows = toEntries(await (await ask(`/__paperboat/hub/files${q(r)}`)).json());
  // A listing replaces the old view of this root. In particular, an export can replace a .pst at
  // the same path or remove it while this page stays open; retaining absent rows makes a later
  // `listedAt` look authoritative when it is not.
  const prefix = `${key(r)}:`;
  for (const k of listed.keys()) if (k.startsWith(prefix)) listed.delete(k);
  for (const row of rows) listed.set(`${key(r)}:${row.path}`, row);
  return rows;
};
export const readPreview = (r: Root, path: string, signal: AbortSignal) =>
  ask(`/__paperboat/hub/preview${q(r, path)}`, { signal, headers: { "X-Paperboat-Page": "1" } });
export const readFlow = async (r: Root, path: string): Promise<StationFlow | StationFlow0> =>
  parseFlow(await (await ask(`/__paperboat/hub/file${q(r, path)}`)).text());
/** A subsystem file (#235), as `readFlow` and `writeFlow` a flow: the same route takes both; `pssFiles` reads them for
 *  the links in a flow (pssLinks.ts): a file's text, and every .pss in the hub or folder. */
export const readPss = async (r: Root, path: string) =>
  parsePss(await (await ask(`/__paperboat/hub/file${q(r, path)}`)).text());
export const pssFiles = (r: Root) => ({
  read: async (path: string) => (await ask(`/__paperboat/hub/file${q(r, path)}`)).text(),
  list: async () => (await listHub(r)).map((e) => e.path).filter((p) => p.endsWith(".pss")),
});
export const writePss = async (r: Root, path: string, file: SubsystemFile) =>
  void (await ask(`/__paperboat/hub/file${q(r, path)}`, { ...page(), body: JSON.stringify(file, null, 2) }));
/** Write a flow's text as it is, to `path` in a hub or folder (Import a flow…): the route Save writes by, whose body is
 *  the file; the same for the desktop and a guest, as far as the server lets the guest write there. */
export const writeFlowText = async (r: Root, path: string, text: string) =>
  void (await ask(`/__paperboat/hub/file${q(r, path)}`, { ...page(), body: text }));
/** Live requests use the same page and server identity checks as Save. */
export async function askLive(
  hub: string,
  path: string,
  body: Record<string, unknown>,
  keepalive = false,
  signal?: AbortSignal,
) {
  const r = await served(`/__paperboat/hub/live${q({ hub }, path)}`, {
    ...page(body),
    keepalive,
    signal: AbortSignal.any([AbortSignal.timeout(10000), ...(signal ? [signal] : [])]),
  });
  return {
    status: r.status,
    body: r.headers.get("content-type")?.includes("application/json")
      ? await r.json()
      : { why: (await refusal(r)).message },
  };
}

/** Hub-wide presence heartbeat / leave (#632). */
export async function postPresence(
  hub: string,
  body: { window: string; flow?: string | null; action?: "heartbeat" | "leave" | "disconnect" },
  keepalive = false,
): Promise<PresenceResponse | null> {
  const r = await served(`/__paperboat/hub/presence${q({ hub })}`, {
    ...page(body),
    keepalive,
  });
  if (!r.ok) return null;
  const data = (await r.json()) as Partial<PresenceResponse>;
  return data && data.self && Array.isArray(data.participants) ? (data as PresenceResponse) : null;
}
// A lost response can mean a successful replacement. Only an explicit
// refusal from the writer lets us keep trusting the previous baseline.
export class UnconfirmedWrite extends Error {}

export async function writeFlow(r: Root, path: string, flow: StationFlow, before?: StationFlow, createOnly = false) {
  const text = JSON.stringify(flow, null, 2);
  const url = `/__paperboat/hub/file${q(r, path)}${createOnly ? "&create=1" : ""}`;
  const request =
    r.hub && before ? served(`${url}&compare=1`, page({ before, text })) : served(url, { ...page(), body: text });
  const response = await request.catch(() => {
    throw new UnconfirmedWrite("The server did not confirm the save. Check the file before retrying.");
  });
  if (!response.ok) {
    if (response.status < 500 || response.headers.has("x-paperboat-msg")) throw await refusal(response);
    throw new UnconfirmedWrite(`The server did not confirm the save (HTTP ${response.status}).`);
  }
}
/** Screenshot and annotate's Save (the kit's): an image or the scene into screenshots/, by the route a flow is
 *  written by (hub_routes.cpp takes only screenshots/<name>.webp, .png or .scene.toml there). */
export const writeShot = async (r: Root, path: string, data: Blob) =>
  void (await ask(`/__paperboat/hub/file${q(r, path)}`, {
    method: "POST",
    headers: { "X-Paperboat-Page": "1" },
    body: data,
  }));
/** Save results… (simplicial#466): the engine writes a run's results, as it kept them, at `path` in the hub or folder
 *  (POST /__paperboat/results/save, hub_routes.cpp). The body is saveResults.ts' `saveBody`. */
export const saveResults = async (r: Root, path: string, body: unknown) =>
  void (await ask(`/__paperboat/results/save${q(r, path)}`, page(body)));
/** The apps, their installation status and the types each opens (`paperboat app list`, apps.toml `opens`); none without the CLI. */
export async function listApps(): Promise<AppEntry[]> {
  try {
    const list = (await (await ask("/__paperboat/hub/apps")).json()) as (AppEntry & { installed?: unknown })[];
    return Array.isArray(list) ? list : [];
  } catch {
    return [];
  }
}
/** What runs now (`paperboat session list`), for Switch app…; none without the CLI. */
export const listSessions = async (): Promise<AppSession[]> => {
  if (GUEST) return [];
  try {
    const list = await (await ask("/__paperboat/hub/sessions")).json();
    return Array.isArray(list) ? list : [];
  } catch {
    return [];
  }
};
/** Another app's page on this hub or folder, at `path` in it (`paperboat app open <app> <root> --no-open`). */
export const openInApp = async (r: Root, app: string, path: string): Promise<{ url: string }> =>
  (await ask(`/__paperboat/hub/open${q(r, path)}&app=${encodeURIComponent(app)}`, page())).json();
/** Open in Malachite: Malachite's page on the hub (`paperboat app open malachite <hub> --no-open`), for the window to
 *  morph into or open as the setting says (the kit's openInApp). */
export const openInMalachite = async (hub: string): Promise<{ url: string }> =>
  (await ask(`/__paperboat/hub/malachite${q({ hub })}`, page())).json();
/** Manage runtimes…: the CLI opens the Paperboat Launcher on its Runtimes page. */
export const manageRuntimes = async () => void (await ask("/__paperboat/launcher", page()));
/** Find in Packages… (a need no index has): the Launcher on its Packages page. */
export const openPackages = async () => void (await ask("/__paperboat/launcher?page=packages", page()));
/** What a file needs, as `paperboat package check` answers (paperboat#259): a row per need. `{ refused }` with the CLI's
 *  words when it ran and refused the list (one range it can't read refuses them all, simplicial#330): the page then
 *  says so on every row. Null when it can't be asked (the page has no server of its own), and the page says nothing. */
export async function checkNeeds(needs: Need[]): Promise<NeedCheck[] | { refused: string } | null> {
  try {
    const r = await served("/__paperboat/package/check", page(needs));
    if (r.status === 502) return { refused: (await r.text()).trim() || "paperboat package check failed" };
    if (!r.ok) return null;
    const rows = (await r.json()) as NeedCheck[];
    return Array.isArray(rows) ? rows : null;
  } catch {
    return null;
  }
}
/** Install the version the check offered (`paperboat package install <package>@<version>`). It goes on in the
 *  page server's background (a build can take minutes): this waits on it, giving `onLine` the CLI's latest line as it
 *  changes; a refusal throws the CLI's words. */
export async function installPackage(name: string, version: string, onLine?: (line: string) => void): Promise<void> {
  const { id } = (await (
    await ask(`/__paperboat/package/install?${new URLSearchParams({ package: name, version })}`, page())
  ).json()) as { id: number };
  await waitInstall(id, name, onLine);
}
async function waitInstall(id: number, name: string, onLine?: (line: string) => void): Promise<number | undefined> {
  let said = "";
  for (;;) {
    const j = (await (await ask(`/__paperboat/package/install?id=${id}`)).json()) as {
      state: string;
      line: string;
      error: string;
      installed?: number;
    };
    if (j.line && j.line !== said && j.state === "working") onLine?.((said = j.line));
    if (j.state === "done") return typeof j.installed === "number" ? j.installed : undefined; // a made package's: what it put in
    if (j.state === "failed") throw new Error(j.error.trim() || `${name} can't be installed`);
    await new Promise((r) => setTimeout(r, 500));
  }
}
/** Make a package from these… (paperboat#259, #282): `paperboat package make` on files of the folder or hub the page
 *  works in (paths in it). A dry run says what it would do; the make goes into the hub's packages/ when the page works in
 *  a hub, else into `to`. A refusal throws the CLI's words. */
export async function makePackage(body: {
  name: string;
  files: string[];
  dry?: boolean;
  to?: string;
  license?: string;
}): Promise<Dry & { hub?: string | null }> {
  return (await (await ask("/__paperboat/package/make", page(body))).json()) as Dry & { hub?: string | null };
}
/** Install it for me now: `package install --from` the made folder, in the background as any install. */
export async function installMade(folder: string, onLine?: (line: string) => void): Promise<number | undefined> {
  const { id } = (await (
    await ask(`/__paperboat/package/install?${new URLSearchParams({ from: folder })}`, page())
  ).json()) as { id: number };
  return waitInstall(id, folder.slice(folder.lastIndexOf("/") + 1), onLine); // what it put in: the made toast says it
}
/** Save as .pbpkg…: `package pack` the made folder into `to`; the CLI's line ("packed …"). */
export const packPackage = async (folder: string, to: string): Promise<string> =>
  (await (await ask("/__paperboat/package/pack", page({ folder, to }))).text()).trim();
/** The block library's Subsystems shelf: the .pss files packages installed (paperboat#259, #282), each read as a .pss
 *  is (one this page can't open is left out); none when the page has no server of its own. */
export async function listSubsystems(): Promise<ShelfPss[]> {
  if (GUEST) return [];
  try {
    const rows = (await (await ask("/__paperboat/subsystems")).json()) as ShelfPss[];
    return (Array.isArray(rows) ? rows : []).flatMap((r) => {
      try {
        return [{ ...r, pss: parsePss(JSON.stringify(r.pss)) }];
      } catch {
        return [];
      }
    });
  } catch {
    return [];
  }
}
/** Paperboat's examples for Simplicial (`paperboat example list`, paperboat#72): Ctrl+K's Open example: <name>. None
 *  without Paperboat, or when the page has no server of its own. */
export async function listExamples(): Promise<Example[]> {
  if (GUEST) return [];
  try {
    const list = (await (await ask("/__paperboat/examples")).json()) as Example[];
    return Array.isArray(list) ? list : [];
  } catch {
    return [];
  }
}
/** Open example: the CLI opens it where it is, in a new window; its banner copies it to `to` (this page's folder).
 *  One of a package you don't have (paperboat#296): it throws the CLI's words with `install` ({package, version,
 *  command}), which the kit's installOffer reads. */
export async function openExample(id: string, to?: string): Promise<void> {
  const r = await served(`/__paperboat/example/open?${new URLSearchParams({ id, ...(to ? { to } : {}) })}`, page());
  if (r.status === 409) {
    const j = (await r.json()) as { error?: string; install?: unknown };
    throw Object.assign(new Error(j.error ?? `${id} is in a package you don't have`), { install: j.install });
  }
  if (!r.ok) throw await refusal(r);
}
/** What installing an example's package would add (`paperboat package install <name> --dry-run`), for the offer. */
export const packagePlan = async (name: string): Promise<unknown> =>
  (await ask(`/__paperboat/package/plan?${new URLSearchParams({ package: name })}`, page())).json();
/** The example banner's Copy (paperboat#75): `paperboat example copy <id> --to <to> --open`; the copy's path. */
export const copyExample = async (id: string, to: string): Promise<string> =>
  (
    (await (await ask(`/__paperboat/example/copy?${new URLSearchParams({ id, to })}`, page())).json()) as {
      path: string;
    }
  ).path;

// ---- The workspace, switched at runtime, and the shared store ----

/**
 * What the page's server works in now, and the home folder (shown as ~). `example`: an example's folder, read-only
 * (paperboat#75): its id (PAPERBOAT_EXAMPLE, or the platform's list; "" when only its place says so) and name.
 */
export type Served = {
  workspace: (Workspace & { example?: { id: string; name: string } }) | null;
  home?: string;
  path?: string;
};
export const getWorkspace = async (): Promise<Served> => (await ask("/__paperboat/workspace")).json();
/** Work in a folder (or the hub that holds it), a hub, the folder or hub of a file (`path`: the file's in it), or nothing. */
export const setWorkspace = async (
  to: { folder: string } | { hub: string } | { file: string } | Record<string, never>,
): Promise<Served> => (await ask("/__paperboat/workspace", page(to))).json();
export const getRecent = async (): Promise<RecentStore> =>
  GUEST ? { version: 1, recent: [] } : (await ask("/__paperboat/recent")).json();
export const clearRecent = async (): Promise<RecentStore> =>
  GUEST ? { version: 1, recent: [] } : (await ask("/__paperboat/recent", page({ clear: true }))).json();
/** settings.json (every app's settings, the kit's schema): read, a patch written by `paperboat settings set` (its lock),
 *  and live: the server holds `?after=<rev>` until the file changes, then answers it. */
export const settingsIO: SettingsIO = GUEST
  ? {
      get: async () => ({}),
      put: async (patch) => patch,
      flush: () => {},
      watch: () => () => {},
    }
  : {
      get: async () => (await ask("/__paperboat/settings")).json(),
      put: async (patch) => (await ask("/__paperboat/settings", page(patch))).json(),
      // the page going (a morph, a close): what is picked and not yet written, in a request that outlives the page
      flush: (patch) => void served("/__paperboat/settings", { ...page(patch), keepalive: true }).catch(() => {}),
      watch: (on) => {
        let live = true,
          rev = -1;
        void (async () => {
          while (live) {
            try {
              const s = await (await ask(`/__paperboat/settings?after=${rev}`)).json();
              if (!live) return;
              if (rev >= 0) on(s);
              rev = Number.isInteger(s?.rev) ? s.rev : 0;
            } catch {
              await new Promise((r) => setTimeout(r, 1000));
            } // the server restarting: try again
          }
        })();
        return () => {
          live = false;
        };
      },
    };

// ---- A flow's station (station/find, station/start): plans/2026-11-26_12-55_psf_pst_rework.md ----

/** Where a station was found: by the flow's path, in the hub, installed, running; `path` is in the hub for the first two. */
export type Place = {
  where: "path" | "workspace" | "installed" | "running";
  path: string;
  name: string;
  version?: string;
  sha256?: string;
  port?: number;
  ws?: string;
};
export type Finding =
  | { found: Place }
  | { missing: { name: string; version?: string }; looked: { where: Place["where"]; at?: string }[] };
/** What to find or start: a flow (or a .pst, a station folder) in a hub or folder, or a station by name. */
export type Which = { hub?: string; folder?: string; path?: string; name?: string; version?: string };

const params = (w: Which) => `?${new URLSearchParams(Object.entries(w).filter((e): e is [string, string] => !!e[1]))}`;

/** The station a flow (or a name) resolves to. */
export const findStation = async (w: Which): Promise<Finding> =>
  GUEST ? { missing: { name: w.name ?? "" }, looked: [] } : (await ask(`/__paperboat/station/find${params(w)}`)).json();
/** Start a station (a .pst or folder in a hub, or an installed one by name): its port, once it is on its way. */
export const startStation = async (w: Which, expectedSha256?: string): Promise<StartedStation> => {
  let url = `/__paperboat/station/start${params(w)}`;
  // a .pst of a hub or folder, and nothing else asked for
  const root: Root | undefined = w.hub ? { hub: w.hub } : w.folder ? { folder: w.folder } : undefined;
  const pst =
    w.path?.endsWith(".pst") && Object.keys(w).every((key) => key === "hub" || key === "folder" || key === "path")
      ? w.path
      : undefined;
  if (GUEST || (root && pst)) {
    if (!root || !pst || (GUEST && !root.hub))
      throw new Error("Choose a visible .pst package from Files or Open .pst.");
    const entry = (await listHub(root)).find((row) => row.kind === "file" && row.path === pst);
    const digest = entry?.station?.sha256;
    if (!entry?.station?.name || !digest || !/^[a-f\d]{64}$/i.test(digest))
      throw new Error(
        "This .pst has no readable station metadata in the hub. Refresh Files and choose a package again.",
      );
    if (
      expectedSha256 !== undefined &&
      (!/^[a-f\d]{64}$/i.test(expectedSha256) || expectedSha256.toLowerCase() !== digest.toLowerCase())
    )
      throw new Error(
        "That station package changed while it was opening. Choose it again to open the current package.",
      );
    url =
      root.folder === undefined
        ? sharedStationStartUrl(root.hub, pst, digest)
        : `/__paperboat/station/start?${new URLSearchParams({ folder: root.folder, path: pst, sha256: digest })}`;
  }
  const started = (await (await ask(url, page())).json()) as unknown;
  return parseStartedStation(started, GUEST);
};
/** What the start of the station on `port` wrote (its build). */
export const stationLog = async (port: number): Promise<string> => {
  if (GUEST && !(await runningStations())?.some((station) => station.port === port))
    throw new Error("That station is not available to this hub.");
  return (await ask(`/__paperboat/station/log?port=${port}`)).text();
};
/** Install the toolkits the start on `port` failed for, then start it again there (the wait screen's Install). */
export const installMissing = async (port: number): Promise<void> => {
  if (GUEST) throw new Error("Station toolkit installation is managed by the server.");
  await ask(`/__paperboat/station/install?port=${port}`, page());
};
/** What the wait screen polls: each station starting or running. */
export type Status = {
  name: string;
  state: "building" | "starting" | "installing" | "failed" | "running";
  stage?: string;
  port: number;
  error?: string;
  /** Failed for these optional toolkits, not installed: the wait screen offers to install them. */
  missing?: string[];
};
/** A running station. Shared guests get only active hub stations and the scratchpad, with package identities;
 *  desktop keeps the existing local list. */
export type Running = { engine: string; port: number; path?: string; version?: string; sha256?: string };
export async function runningStations(): Promise<Running[] | null> {
  try {
    const list = (await (await ask("/__paperboat/stations")).json()) as unknown;
    if (!Array.isArray(list)) return null;
    const stations = list.flatMap((item): Running[] => {
      if (
        !item ||
        typeof item !== "object" ||
        typeof item.engine !== "string" ||
        !item.engine ||
        !Number.isInteger(item.port) ||
        item.port < 1 ||
        item.port > 65535 ||
        (item.path !== undefined && typeof item.path !== "string") ||
        (item.version !== undefined && typeof item.version !== "string") ||
        (item.sha256 !== undefined && typeof item.sha256 !== "string")
      )
        return [];
      const scratchpad = item.engine === "scratchpad" && item.path === undefined;
      if (
        GUEST &&
        !scratchpad &&
        (typeof item.path !== "string" ||
          !item.path.endsWith(".pst") ||
          item.path.startsWith("/") ||
          item.path.includes("\\") ||
          /(^|\/)\.\.(\/|$)/.test(item.path) ||
          typeof item.sha256 !== "string" ||
          !/^[a-f\d]{64}$/i.test(item.sha256))
      )
        return [];
      return [
        {
          engine: item.engine,
          port: item.port,
          ...(item.path !== undefined ? { path: item.path } : {}),
          ...(item.version !== undefined ? { version: item.version } : {}),
          ...(item.sha256 !== undefined ? { sha256: item.sha256 } : {}),
        },
      ];
    });
    const counts = new Map<number, number>();
    for (const station of stations) counts.set(station.port, (counts.get(station.port) ?? 0) + 1);
    return stations.filter((station) => counts.get(station.port) === 1);
  } catch {
    return null;
  }
}
export const stationStatus = async (): Promise<Status[]> =>
  GUEST ? [] : (((await (await ask("/__paperboat/status")).json()) as { stations?: Status[] }).stations ?? []);
