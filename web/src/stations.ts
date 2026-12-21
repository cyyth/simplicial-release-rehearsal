// Desktop finding probes recent and local stations for their hello. Shared pages use only the authenticated hub's
// station list and never probe machine ports.
import { readStored, writeStored } from "@paperboatlab/ui";
import { APP_BASE, GUEST, runningStations, type Row, type Running } from "./hubs.ts";
import { stationSearch } from "./stationLink.ts";

/** A running station has a connection URL; a visible shared package has a path and starts when selected. */
export type Found = { url?: string; name: string; version?: string; sha256?: string; path?: string; port?: number };

const RECENT = "simplicial.stations";
const PORTS = Array.from({ length: 12 }, (_, i) => 51301 + i);
const isList = (v: unknown): v is string[] => Array.isArray(v) && v.every((s) => typeof s === "string");

/** What was typed as a station's address: a port, host:port, or a ws/http URL. "" when it can't be one. */
export function toAddress(typed: string): string {
  const s = typed.trim().replace(/\/+$/, "");
  if (/^\d{2,5}$/.test(s)) return `ws://localhost:${s}`;
  if (/^wss?:\/\/[^\s/]+/.test(s)) return s;
  if (/^https?:\/\/[^\s/]+/.test(s)) return s.replace(/^http/, "ws");
  if (/^[\w.-]+:\d{2,5}$/.test(s)) return `ws://${s}`;
  return "";
}

export const recent = (): string[] => readStored(RECENT, isList) ?? [];
export function remember(url: string) {
  writeStored(RECENT, [url, ...recent().filter((u) => u !== url)].slice(0, 8));
}

/** The same-app gateway route for one active hub station host. */
export const stationUrl = (port: number) => (GUEST ? `${APP_BASE}/ws/station/${port}` : `ws://localhost:${port}`);

/** Read the station's port from its desktop socket URL or shared gateway path. */
export function stationPortOf(url: string, guest = GUEST): number {
  const found = guest ? /\/ws\/station\/(\d+)\/?$/.exec(url) : /:(\d+)/.exec(url.replace(/^wss?:\/\//, ""));
  const port = Number(found?.[1] ?? 0);
  return Number.isInteger(port) && port > 0 && port <= 65535 ? port : 0;
}

export function foundRunning(running: Running): Found {
  const scratchpad = running.engine === "scratchpad" && running.path === undefined;
  return {
    url: stationUrl(running.port),
    name: running.engine,
    port: running.port,
    ...(running.path !== undefined ? { path: running.path } : {}),
    ...(!scratchpad && running.version !== undefined ? { version: running.version } : {}),
    ...(!scratchpad && running.sha256 !== undefined ? { sha256: running.sha256 } : {}),
  };
}

/** Visible shared `.pst` rows that do not already represent the same running package. */
export function sharedPackageChoices(rows: readonly Row[], running: readonly Found[]): Found[] {
  return rows.flatMap((row): Found[] => {
    const station = row.station;
    const parts = row.path.split("/");
    if (
      row.kind !== "file" ||
      !row.path.endsWith(".pst") ||
      row.path.startsWith("/") ||
      row.path.includes("\\") ||
      parts.some((part) => !part || part === "." || part === "..") ||
      !station?.name ||
      !station.sha256 ||
      !/^[a-f\d]{64}$/i.test(station.sha256)
    )
      return [];
    if (
      running.some(
        (active) =>
          active.path === row.path &&
          active.name === station.name &&
          active.version === station.version &&
          active.sha256?.toLowerCase() === station.sha256?.toLowerCase(),
      )
    )
      return [];
    return [
      {
        name: station.name,
        path: row.path,
        ...(station.version !== undefined ? { version: station.version } : {}),
        sha256: station.sha256,
      },
    ];
  });
}

/** A connected scratchpad is a known station even on an older gateway without the shared station catalogue. The page
 *  must be open on the exact hub-scoped route and the station hello must identify itself as the scratchpad. */
export function connectedSharedScratchpad(
  connected: boolean,
  engine: string,
  url: string,
  appBase: string,
): Running | undefined {
  const port = stationPortOf(url, true);
  return connected && engine === "scratchpad" && port && url === `${appBase}/ws/station/${port}`
    ? { engine, port }
    : undefined;
}

/** A missing shared catalogue may expose only the already-connected default scratchpad. A valid empty catalogue or a
 *  package connection never falls back to it. */
export function sharedStationChoices(running: readonly Running[] | null, connected?: Found): Found[] {
  if (running !== null) return running.map(foundRunning);
  return connected?.name === "scratchpad" && connected.port ? [connected] : [];
}

/** A running package is the same station only when its visible path, name, version and digest all match. */
export function sameRunningStation(
  running: Running | undefined,
  station: { name: string; path?: string; version?: string; sha256?: string },
): boolean {
  if (!running || running.engine !== station.name) return false;
  if (station.name === "scratchpad" && !station.path && !station.version && !station.sha256)
    return running.engine === "scratchpad" && !running.path;
  return (
    !!station.path &&
    !!station.sha256 &&
    running.path === station.path &&
    running.version === station.version &&
    running.sha256?.toLowerCase() === station.sha256.toLowerCase()
  );
}

/** Where to look: the recent ones first, then the local station ports; each once. */
export function candidates(recentUrls: string[], host = "localhost"): string[] {
  return [...new Set([...recentUrls, ...PORTS.map((p) => `ws://${host}:${p}`)])];
}

/** Ask one address for its hello (a busy station can take a second or two); undefined when nothing answers in time. */
export function probe(url: string, ms = 4000): Promise<Found | undefined> {
  if (GUEST) return Promise.resolve(undefined);
  return new Promise((done) => {
    let ws: WebSocket;
    try {
      ws = new WebSocket(url);
    } catch {
      done(undefined);
      return;
    }
    const end = (f?: Found) => {
      clearTimeout(t);
      ws.onmessage = ws.onerror = ws.onclose = null;
      ws.close();
      done(f);
    };
    const t = setTimeout(() => end(), ms);
    ws.onerror = ws.onclose = () => end();
    ws.onmessage = (e) => {
      try {
        const m = JSON.parse(String(e.data)) as { type?: string; engine?: string; version?: string };
        if (m.type === "hello") end({ url, name: m.engine || url, version: m.version });
      } catch {
        /* a binary frame or not ours: wait for the hello */
      }
    };
  });
}

/** The port Simplicial starts its scratchpad on (simplicial_engine.cpp's start_scratchpad): taken, it starts none. */
export const SCRATCHPAD_PORT = 51301;

/** Whether `f` is a scratchpad on this machine that this Simplicial didn't start: it isn't in `running`, its stations
 *  (null: not known, so no). It is another Simplicial's, and is never taken for this one's (#574). */
export function othersScratchpad(f: Found, running: readonly Running[] | null): boolean {
  const port = Number(/^ws:\/\/(?:localhost|127\.0\.0\.1):(\d+)$/.exec(f.url ?? "")?.[1] ?? 0);
  return (
    f.name === "scratchpad" && !!port && !!running && !running.some((r) => r.port === port && r.engine === "scratchpad")
  );
}

/** Whether another Simplicial's scratchpad is on the scratchpad's port. */
export async function scratchpadTaken(): Promise<boolean> {
  const f = await probe(`ws://localhost:${SCRATCHPAD_PORT}`);
  return !!f && othersScratchpad(f, await runningStations());
}

/** Open the page on another station. A deliberate switch clears any previous flow or package start intent. */
export function openStation(url: string) {
  if (GUEST) {
    const prefix = `${APP_BASE}/ws/station/`;
    if (!url.startsWith(prefix) || !stationPortOf(url)) return;
  } else remember(url);
  location.search = stationSearch(url, location.search);
}
