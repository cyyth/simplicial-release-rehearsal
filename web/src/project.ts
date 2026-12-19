// Projects (from legacy's project.ts): a flow file (`name.psf`), format 1 (plans/2026-11-26_12-55_psf_pst_rework.md): a
// child of one station, holding only what differs from the station's starter (its overrides, the flow's own variables,
// the flow, the Board, the run), pointing to the station by name, version, sha256 and a path relative to the file. Pure
// functions: the diff from the starter and applying it back (what no longer fits kept apart, like a lost block), building
// a file, reading and checking one (format 0, full copies, still reads), and what the browser keeps (the autosave). The shapes are `StationFlow`/`StationFlow0` in protocol.ts, generated from the schema.
import { readStored as read, writeStored as write } from "@paperboatlab/ui";
import { FLOW_FORMAT, parseFlow as parseFile } from "@paperboatlab/ui/flowfile";
import type {
  BoardLayout,
  Graph,
  ObjectDef,
  ObjectOverride,
  Overrides,
  RunSettings,
  Station,
  StationFlow,
  StationFlow0,
  StationObject,
  StationRef,
  Variable,
  Variables,
} from "./protocol.ts";

/** The format version this app writes and reads (and 0, read and written as 1). A newer file is refused. */
export const PROJECT_VERSION = FLOW_FORMAT;

/** What the station started with (the first variables.load and station.load): what overrides are against. */
export type Starter = { station: Station | null; variables: Variables };
/** The station's objects and every variable as the page holds them now. */
export type Now = { station: Station | null; variables: Variables };

const same = (a: unknown, b: unknown) => JSON.stringify(a) === JSON.stringify(b);
/** `o[k] = v`, also for the key `__proto__`, which an assignment takes as the object's prototype (a key in a file is any text). */
function put<T>(o: Record<string, T>, k: string, v: T) {
  Object.defineProperty(o, k, { value: v, writable: true, enumerable: true, configurable: true });
}
const keysOf = (...os: (object | undefined)[]) => [...new Set(os.flatMap((o) => Object.keys(o ?? {})))];

/** What `now` changed of the starter: its overrides (equal or empty parts left out) and the flow's own variables. */
export function diff(starter: Starter, now: Now): { overrides: Overrides; own: Variables } {
  const names = new Set(starter.variables.map((v) => v.name));
  const variables: NonNullable<Overrides["variables"]> = {};
  for (const sv of starter.variables) {
    const cur = now.variables.find((v) => v.name === sv.name);
    if (!cur || same(sv, cur)) continue; // a station variable can't be removed: it comes back
    const changed = keysOf(sv, cur).filter((k) => !same(sv[k as keyof Variable], cur[k as keyof Variable]));
    put(
      variables,
      sv.name,
      changed.length === 1 && changed[0] === "value" && cur.value !== undefined
        ? cur.value
        : Object.fromEntries(changed.map((k) => [k, cur[k as keyof Variable] ?? null])),
    );
  }
  const overrides: Overrides = {};
  if (Object.keys(variables).length) overrides.variables = variables;
  const base = starter.station?.objects ?? [];
  const objs = now.station?.objects ?? [];
  if (starter.station && now.station) {
    const ids = new Set(base.map((o) => o.id));
    const objects: Record<string, ObjectOverride> = {};
    for (const o of base) {
      const cur = objs.find((x) => x.id === o.id);
      if (!cur) continue;
      const props = Object.fromEntries(
        keysOf(o.props, cur.props)
          .filter((k) => cur.props?.[k] !== undefined && !same(o.props?.[k], cur.props[k]))
          .map((k) => [k, cur.props![k]]),
      );
      const links = Object.fromEntries(
        keysOf(o.links, cur.links)
          .filter((k) => !same(o.links?.[k], cur.links?.[k]))
          .map((k) => [k, cur.links?.[k] ?? null]),
      );
      const one: ObjectOverride = {
        ...(Object.keys(props).length ? { props } : {}),
        ...(Object.keys(links).length ? { links } : {}),
        ...(cur.pos && !same(o.pos, cur.pos) ? { pos: cur.pos } : {}),
      };
      if (Object.keys(one).length) put(objects, o.id, one);
    }
    if (Object.keys(objects).length) overrides.objects = objects;
    const added = objs.filter((o) => !ids.has(o.id));
    if (added.length) overrides.added = added;
    const removed = base.filter((o) => !objs.some((x) => x.id === o.id)).map((o) => o.id);
    if (removed.length) overrides.removed = removed;
  }
  return { overrides, own: now.variables.filter((v) => !names.has(v.name)) };
}

/** An override that doesn't fit the station: where (`objects.cart-1.mass`), why, and the override alone (kept or removed). */
export type Misfit = { key: string; why: string; part: Overrides };

/** Two sets of overrides as one (`b` wins on the same value). */
export function mergeOverrides(a: Overrides, b: Overrides): Overrides {
  const out: Overrides = {};
  const variables = { ...a.variables, ...b.variables };
  if (Object.keys(variables).length) out.variables = variables;
  const objects: Record<string, ObjectOverride> = { ...a.objects };
  for (const [id, o] of Object.entries(b.objects ?? {})) {
    const was = objects[id] ?? {};
    const props = { ...was.props, ...o.props },
      links = { ...was.links, ...o.links };
    put(objects, id, {
      ...(Object.keys(props).length ? { props } : {}),
      ...(Object.keys(links).length ? { links } : {}),
      ...((o.pos ?? was.pos) ? { pos: o.pos ?? was.pos } : {}),
    });
  }
  if (Object.keys(objects).length) out.objects = objects;
  const added = [...(a.added ?? []).filter((x) => !b.added?.some((y) => y.id === x.id)), ...(b.added ?? [])];
  if (added.length) out.added = added;
  const removed = [...new Set([...(a.removed ?? []), ...(b.removed ?? [])])];
  if (removed.length) out.removed = removed;
  return out;
}

/** The starter with `overrides` applied, against the station's object types (`defs`; null: not known, not checked).
 *  What doesn't fit is left out and listed (E4, E9); `label` names the station in the reasons ("tank-rig 0.3.0"). */
export function applyOverrides(
  starter: Starter,
  ov: Overrides | undefined,
  defs: ObjectDef[] | null,
  label: string,
): Now & { misfits: Misfit[] } {
  const misfits: Misfit[] = [];
  const variables = starter.variables.map((v) => ({ ...v }));
  for (const [name, x] of Object.entries(ov?.variables ?? {})) {
    const i = variables.findIndex((v) => v.name === name);
    if (i < 0) {
      misfits.push({
        key: `variables.${name}`,
        why: `${label} has no variable ${name}`,
        part: { variables: { [name]: x } },
      });
      continue;
    }
    if (typeof x !== "object") {
      variables[i] = { ...variables[i], value: x };
      continue;
    }
    const v: Record<string, unknown> = { ...variables[i] };
    for (const [k, val] of Object.entries(x))
      if (val === null) delete v[k];
      else put(v, k, val);
    variables[i] = v as Variable;
  }
  if (!starter.station) {
    for (const [id, o] of Object.entries(ov?.objects ?? {}))
      misfits.push({ key: `objects.${id}`, why: `${label} has no objects`, part: { objects: { [id]: o } } });
    for (const o of ov?.added ?? [])
      misfits.push({ key: `added.${o.id}`, why: `${label} has no objects`, part: { added: [o] } });
    return { station: null, variables, misfits };
  }
  const gone = new Set(ov?.removed ?? []);
  const objects: StationObject[] = starter.station.objects.filter((o) => !gone.has(o.id)).map((o) => ({ ...o }));
  for (const [id, o] of Object.entries(ov?.objects ?? {})) {
    const i = objects.findIndex((x) => x.id === id);
    if (i < 0) {
      misfits.push({ key: `objects.${id}`, why: `no object ${id}`, part: { objects: { [id]: o } } });
      continue;
    }
    const def = defs?.find((d) => d.type === objects[i].type);
    const props = { ...objects[i].props },
      links = { ...objects[i].links };
    for (const [k, val] of Object.entries(o.props ?? {})) {
      if (def && !def.props.some((p) => p.id === k))
        misfits.push({
          key: `objects.${id}.${k}`,
          why: `${id} has no property ${k}`,
          part: { objects: { [id]: { props: { [k]: val } } } },
        });
      else put(props, k, val);
    }
    for (const [k, to] of Object.entries(o.links ?? {})) {
      if (def && !def.links.includes(k))
        misfits.push({
          key: `objects.${id}.${k}`,
          why: `${id} has no link ${k}`,
          part: { objects: { [id]: { links: { [k]: to } } } },
        });
      else if (to === null) delete links[k];
      else put(links, k, to);
    }
    objects[i] = {
      ...objects[i],
      ...(Object.keys(props).length ? { props } : {}),
      ...(Object.keys(links).length || objects[i].links ? { links } : {}),
      ...(o.pos ? { pos: o.pos } : {}),
    };
  }
  for (const o of ov?.added ?? []) {
    if (objects.some((x) => x.id === o.id))
      misfits.push({ key: `added.${o.id}`, why: `${label} has its own ${o.id}`, part: { added: [o] } });
    else if (defs && !defs.some((d) => d.type === o.type))
      misfits.push({ key: `added.${o.id}`, why: `${o.id}: ${label} has no ${o.type}`, part: { added: [o] } });
    else objects.push(o);
  }
  return { station: { ...starter.station, objects }, variables, misfits };
}

/** A flow file put on its station's starter, as File › Open and a station started on it (psf.load, #261) put it: the
 *  canvas, the station's objects and every variable (the file's own after the station's), and what doesn't fit. */
export function opened(
  doc: StationFlow | StationFlow0,
  starter: Starter,
  defs: ObjectDef[] | null,
  label: string,
): Now & { flow: Graph; misfits: Misfit[] } {
  const f = doc.paperboat === 0 ? upgrade(doc, starter) : doc;
  const r = applyOverrides(starter, f.overrides, defs, label);
  return { flow: f.flow, station: r.station, variables: [...r.variables, ...(f.variables ?? [])], misfits: r.misfits };
}

/** A format 0 file (full copies) as format 1: its diff from the starter. */
export function upgrade(f: StationFlow0, starter: Starter): StationFlow {
  const { overrides, own } = diff(starter, {
    station: f.station_objects ?? starter.station,
    variables: f.variables ?? starter.variables,
  });
  return buildProject({
    station: { name: f.station },
    flow: f.flow,
    overrides,
    variables: own,
    board: f.board,
    run: f.run,
  });
}

/** `to` as a path relative to the file `from` (both hub paths, with /): "flows/a.psf", "stations/b.pst" → "../stations/b.pst". */
export function relPath(from: string, to: string): string {
  const a = from.split("/").slice(0, -1),
    b = to.split("/");
  let i = 0;
  while (i < a.length && i < b.length - 1 && a[i] === b[i]) i++;
  return [...a.slice(i).map(() => ".."), ...b.slice(i)].join("/");
}

/** A path relative to the file `from` as a hub path; "" when it leaves the hub, or is absolute. */
export function besidePath(from: string, rel: string): string {
  // an absolute path (/x, C:/x, C:\x, \\server) names no place in the hub: refused, never joined
  if (/^([/\\]|[A-Za-z]:)/.test(rel)) return "";
  const out: string[] = from.split("/").slice(0, -1);
  for (const part of rel.split("/")) {
    if (part === "..") {
      if (!out.length) return "";
      out.pop();
    } else if (part && part !== ".") out.push(part);
  }
  return out.join("/");
}

type Parts = {
  station: StationRef;
  flow: Graph;
  overrides?: Overrides;
  variables?: Variables;
  board?: BoardLayout;
  run?: RunSettings;
};

/** The flow file for these parts: empty/absent parts are left out, so the file stays small and readable. */
export function buildProject({ station, flow, overrides, variables, board, run }: Parts): StationFlow {
  return {
    paperboat: PROJECT_VERSION,
    station,
    ...(overrides && Object.keys(overrides).length > 0 ? { overrides } : {}),
    ...(variables && variables.length > 0 ? { variables } : {}),
    flow,
    ...(board ? { board } : {}),
    ...(run && Object.keys(run).length > 0 ? { run } : {}),
  };
}

/** The station a file was made on, in either format. */
export const stationOf = (f: StationFlow | StationFlow0): StationRef =>
  f.paperboat === 0 ? { name: f.station } : f.station;

/** A flow file's text as a project (format 1, or 0), or an error that says why not (for "Can't open x: …"); reading
 *  changes nothing. The check is the kit's, so Malachite says the same about a damaged file (paperboat-ui#101). */
export function parseFlow(text: string): StationFlow | StationFlow0 {
  let data: unknown;
  try {
    data = JSON.parse(text);
  } catch {
    return parseFile<StationFlow | StationFlow0>(text); // says why
  }
  if (!isObj(data) || !("board" in data)) return parseFile<StationFlow | StationFlow0>(text);
  // The Board's layout is read where it is used (board/boardLayout.ts: one the Board can't place opens the flow with
  // the automatic layout, and says so), not here: the kit's check would refuse the whole file for it, and the page
  // would show nothing but Start. The rest of the file is checked as ever.
  const { board, ...rest } = data;
  const doc = parseFile<StationFlow | StationFlow0>(JSON.stringify(rest));
  return board === undefined ? doc : { ...doc, board: board as BoardLayout };
}

const isObj = (v: unknown): v is Record<string, unknown> => typeof v === "object" && v !== null && !Array.isArray(v);
const isText = (v: unknown): v is string => typeof v === "string";
const isNum = (v: unknown): v is number => typeof v === "number" && Number.isFinite(v);

// ---- What the browser keeps: the autosave (Open recent is the store every app shares: hubs.ts) ----

/** Unsaved work kept in this browser: its file's path (in `hub` or `folder`, if it has a place), when, and what it held. */
export type Stored = {
  name: string;
  hub?: string;
  folder?: string;
  savedAt: number;
  /** Disk may already differ even if this draft matches the opening view. */
  pendingWrite?: boolean;
  /** Offline children of linked subsystems. The project keeps the complete .psf records. */
  expanded?: Graph;
  /** An older or incomplete view must never replace a file. */
  copyOnly?: boolean;
  project: StationFlow | StationFlow0;
};

const autosaveKey = (engine: string) => `simplicial.autosave:${engine}`;

const isStored = (v: unknown): v is Stored =>
  isObj(v) && isText(v.name) && isNum(v.savedAt) && isObj(v.project) && "flow" in v.project;

/** The unsaved work of this station's last session, kept as it happens. */
export const loadAutosave = (engine: string): Stored | undefined => read(autosaveKey(engine), isStored);
export const saveAutosave = (engine: string, s: Stored) => write(autosaveKey(engine), s);
export const clearAutosave = (engine: string) => write(autosaveKey(engine), undefined);
