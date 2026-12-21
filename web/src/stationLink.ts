// A flow and its station (plans/2026-11-26_12-55_psf_pst_rework.md): what the page says when it opens a flow on its
// station (E2, E3, E4, E8, the places E1 looked), and the page's address across a station switch (`?open=`). Pure, so
// it is tested; App.tsx does the asking, opening and saving.
import { say, type Said } from "./messages.ts";
import { besidePath, type Misfit } from "./project.ts";
import type { Row, Finding, Place, Root, Which } from "./hubs.ts";
import type { StationRef } from "./protocol.ts";

/** A station as the messages name it: "cart-pole 0.2.0". */
export const named = (s: { name: string; version?: string }) => (s.version ? `${s.name} ${s.version}` : s.name);
/** Older shared scratchpads wrote {name:""} when host lookup was unavailable. The shared hub always has its own
 * scratchpad, so this exact empty reference stays bound to it even when a package station is currently connected. */
export function sharedStation(ref: StationRef): StationRef {
  return ref.name === "" && Object.keys(ref).length === 1 ? { name: "scratchpad" } : ref;
}

/** Whether a PSF already names the exact station currently open at `at`. A normal Save refreshes a re-export's
 *  digest or a moved station's relative path when this returns false. */
export function sameStationReference(ref: StationRef, at: Place, psfPath: string): boolean {
  const made = sharedStation(ref);
  if (made.name === "scratchpad" && !made.path && !made.version && !made.sha256)
    return at.name === "scratchpad" && !at.path && !at.version && !at.sha256;
  return (
    made.name === at.name &&
    made.version === at.version &&
    (made.sha256 === undefined ? at.sha256 === undefined : made.sha256.toLowerCase() === at.sha256?.toLowerCase()) &&
    made.path !== undefined &&
    besidePath(psfPath, made.path) === at.path
  );
}

/** The header a flow file gets for a station (`s`: as found, or as the file had it): its name, and its version and
 *  sha256 when it has them; `path`, when given, where the station is from the file. */
export const refOf = (s: { name: string; version?: string; sha256?: string }, path?: string): StationRef => ({
  name: s.name,
  ...(s.version ? { version: s.version } : {}),
  ...(s.sha256 ? { sha256: s.sha256 } : {}),
  ...(path !== undefined ? { path } : {}),
});
const many = (n: number, one: string) => `${n} ${one}${n === 1 ? "" : "s"}`;

/** A toast's words (the catalogue's, messages.ts), and the key it offers (`act`: E2's Save, E3/E4's Review), which
 *  App.tsx wires. */
export type Note = Said & { state?: "done" | "warning"; act?: "save" | "review" };

/** Where E1 looked, as its list: [where, what that is]. */
export function lookedList(f: Extract<Finding, { missing: unknown }>, hub?: string): [string, string][] {
  return f.looked.map((l): [string, string] =>
    l.where === "path"
      ? [l.at ?? "", "the flow's path"]
      : l.where === "workspace"
        ? [hub ?? "the hub", "the hub"]
        : l.where === "installed"
          ? ["installed stations", "yours and the examples"]
          : ["running stations", "on this computer"],
  );
}

/** Where a found station is, in words: its hub path, or the kind of place. */
const whereText = (p: Place) =>
  p.where === "path" || p.where === "workspace"
    ? p.path
    : p.where === "installed"
      ? "the installed stations"
      : "a running station";

/** E2: the flow opened on its station found elsewhere than its path (null when it was at its path, or it had none). */
export function movedNote(file: string, made: StationRef, at: Place): Note | null {
  if (at.where === "path" || !made.path) return null;
  return {
    ...say("simplicial.msg.flow-station-moved", { file, station: at.name, where: whereText(at), was: made.path }),
    state: "done",
    act: "save",
  };
}

/** Whether a flow opened is unsaved from the start, its station reference to be written again: its station found
 *  elsewhere than its path (E2, `movedNote`), or taken on a station that calls itself another name (`use`: Use it, Open
 *  on this station, #263). On the very station it names, at its path, it is as it was saved, though `use` took it there
 *  (a window opened on the file, Malachite's Open in Simplicial: Morph QA N2). */
export function openedChanged(o: { use: boolean; made: StationRef; place: Place | null; engine: string }): boolean {
  if (o.place && movedNote("", o.made, o.place)) return true;
  return o.use && o.made.name !== (o.place?.name ?? o.engine);
}

/** E3 and E4: another version, or the same one changed (its sha256), and the changes that don't fit; null when all is well. */
export function versionNote(
  file: string,
  made: StationRef,
  at: { name: string; version?: string; sha256?: string },
  misfits: readonly Misfit[],
): Note | null {
  const n = misfits.length;
  const fit = n ? `${n === 1 ? "1 of its changes doesn't" : `${n} of its changes don't`} fit.` : null;
  const act: Partial<Note> = n ? { act: "review" } : {};
  if (made.version && at.version && made.version !== at.version)
    return {
      ...say("simplicial.msg.flow-other-version", {
        station: at.name,
        version: at.version,
        file,
        made: made.version,
        fit,
      }),
      state: "warning",
      ...act,
    };
  if (made.sha256 && at.sha256 && made.sha256 !== at.sha256)
    return {
      ...say("simplicial.msg.flow-station-changed", { station: named(at), file, fit }),
      state: "warning",
      ...act,
    };
  return n
    ? {
        ...say("simplicial.msg.flow-misfits", {
          changes: many(n, "change"),
          file,
          verb: n === 1 ? "doesn't" : "don't",
          station: named(at),
        }),
        state: "warning",
        act: "review",
      }
    : null;
}

/** E8: saved in another hub than its station's. */
export const apartNote = (file: string, station: string, from: string, to: string): Note => ({
  ...say("simplicial.msg.saved-apart", { file, to, station, from }),
  state: "warning",
});

/**
 * What opening a flow does when its station isn't this window's (#263). The window that opened on the file (`auto`,
 * `?open=` with no station yet) switches to the flow's station; another asks first (E5: Switch, New window). But the
 * window that switch started (`started`, `?start=`) whose station calls itself another name than the flow's (a
 * station whose engine name isn't its station.toml name) doesn't offer Switch again: a switch would start another
 * copy of it, which would call itself the same, and so on. It says which names differ and offers to open it here.
 */
export const otherWay = (o: { auto: boolean; started: boolean }): "switch" | "ask" | "started" =>
  o.started ? "started" : o.auto ? "switch" : "ask";

/** The word for a started station that calls itself another name than the flow's (`otherWay`'s "started"). */
export const startedNote = (file: string, flow: string, engine: string) => ({
  title: `Open ${file} on ${engine}?`,
  text: [
    `Simplicial started ${flow} for ${file}, but it calls itself ${engine}, not ${flow}. Open ${file} on this station, or cancel; ` +
      "starting it again would start another copy under the same name.",
  ],
});

/** What starts a found station: its .pst or folder in the hub or folder, or an installed one by name; nothing when it runs. */
export const startOf = (p: Place, root?: Root): Which | null =>
  p.port
    ? null
    : (p.where === "path" || p.where === "workspace") && root
      ? { ...root, path: p.path }
      : { name: p.name, version: p.version };

/** The page's address after a station switch: the station, the file to open on it (`<hub>:<path>`; no hub: in the
 *  folder the page's server works in), whether to take it on this station whatever it names (`use`), what started the station. */
export type Opening = {
  station?: string;
  open?: { hub?: string; path: string };
  use?: boolean;
  start?: Which;
  nostation?: boolean;
};

export function toSearch(o: Opening, now = ""): string {
  const q = new URLSearchParams(now);
  for (const k of ["station", "open", "use", "start", "nostation"]) q.delete(k);
  if (o.station) q.set("station", o.station);
  if (o.open) q.set("open", `${o.open.hub ?? ""}:${o.open.path}`);
  if (o.use) q.set("use", "1");
  if (o.start) q.set("start", JSON.stringify(o.start));
  if (o.nostation) q.set("nostation", "1");
  return q.toString();
}

/** A deliberate station selection drops an old flow/start intent, keeping unrelated page preferences. */
export function stationSearch(station: string, now = ""): string {
  const q = new URLSearchParams(now);
  for (const key of ["open", "use", "start", "nostation"]) q.delete(key);
  q.set("station", station);
  return q.toString();
}

export function fromSearch(search: string): Opening {
  const q = new URLSearchParams(search);
  const open = q.get("open"),
    start = q.get("start");
  const i = open?.indexOf(":") ?? -1;
  let which: Which | undefined;
  try {
    which = start ? (JSON.parse(start) as Which) : undefined;
  } catch {
    which = undefined;
  }
  return {
    ...(q.get("station") ? { station: q.get("station")! } : {}),
    // `<hub>:<path>`; a bare path (another app's `?open=`, Malachite's Open in Simplicial) is in the server's folder
    ...(open
      ? { open: i >= 0 ? { ...(i > 0 ? { hub: open.slice(0, i) } : {}), path: open.slice(i + 1) } : { path: open } }
      : {}),
    ...(q.get("use") ? { use: true } : {}),
    ...(which ? { start: which } : {}),
    ...(q.get("nostation") ? { nostation: true } : {}),
  };
}

// A guest can follow an exact package reference in the visible listing. The gateway
// still authorizes the switch. Different packages require an explicit choice.
export function sharedPackage(
  ref: StationRef,
  path: string | undefined,
  rows: readonly Row[],
  allowChanged = false,
): Finding | null {
  if (path === undefined && ref.sha256 === undefined && !allowChanged) return null;
  const candidates = rows.flatMap((row) => {
    const station = row.station;
    if (
      row.kind !== "file" ||
      !row.path.endsWith(".pst") ||
      row.path.startsWith("/") ||
      row.path.includes("\\") ||
      row.path.split("/").some((part) => !part || part === "." || part === "..") ||
      !station ||
      station.name !== ref.name ||
      !station.sha256 ||
      !/^[a-f\d]{64}$/i.test(station.sha256)
    )
      return [];
    return [{ path: row.path, station }];
  });
  // An exact saved path wins. If that path moved, or its package was rebuilt, `allowChanged` may
  // follow the saved digest, version, or a sole same-name package so the normal moved/changed notice
  // can explain it. Two same-name copies stay ambiguous without an exact path or digest.
  const exact = (matches: typeof candidates) =>
    matches.filter(
      (candidate) =>
        (ref.version === undefined || candidate.station.version === ref.version) &&
        (ref.sha256 === undefined || ref.sha256.toLowerCase() === candidate.station.sha256?.toLowerCase()),
    );
  const fallback = (matches: typeof candidates) => {
    const byVersion =
      ref.version === undefined ? matches : matches.filter((candidate) => candidate.station.version === ref.version);
    return byVersion.length === 1
      ? byVersion[0]
      : byVersion.length === 0 && matches.length === 1
        ? matches[0]
        : undefined;
  };
  const atPath = path === undefined ? candidates : candidates.filter((candidate) => candidate.path === path);
  const exactAtPath = exact(atPath);
  let selected = exactAtPath.length === 1 ? exactAtPath[0] : undefined;
  if (!selected && allowChanged) {
    if (atPath.length === 1 && exactAtPath.length === 0) selected = atPath[0];
    else if (atPath.length === 0) {
      const exactElsewhere = exact(candidates);
      selected =
        exactElsewhere.length === 1
          ? exactElsewhere[0]
          : exactElsewhere.length === 0
            ? fallback(candidates)
            : undefined;
    }
  }
  if (!selected) return null;
  const { path: foundPath, station } = selected;
  const sha256 = station.sha256;
  if (!sha256) return null;
  return {
    found: {
      where: "path",
      path: foundPath,
      name: station.name,
      ...(station.version !== undefined ? { version: station.version } : {}),
      sha256,
    },
  };
}
