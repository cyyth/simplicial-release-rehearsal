// Hub-wide presence for Simplicial (#632): polls the page server for visible participants and groups
// windows by stable actor identity through @paperboatlab/collab/presence so one person with several
// windows collapses to one entry while different people with the same display name stay distinct.
import { people as groupPeople, type Participant } from "@paperboatlab/collab/presence";
import type { FilePerson } from "@paperboatlab/ui/files";
import type { PeopleMenuRow } from "@paperboatlab/ui";
import { useEffect, useState } from "react";
import { postPresence } from "./hubs.ts";

/** One stable window identifier per browser tab, shared by hub presence and live flow editing. */
export const WINDOW_ID =
  typeof crypto !== "undefined" && typeof crypto.randomUUID === "function"
    ? crypto.randomUUID()
    : `win-${Math.random().toString(36).slice(2)}`;

export type ServerParticipant = {
  actor: string;
  name: string;
  color: number;
  documents: (string | null)[];
  online: boolean;
  lostAt: number;
};

export type PresenceResponse = {
  self: { actor: string; name: string; color: number };
  participants: ServerParticipant[];
};

export type HubPresence = {
  actor: string;
  name: string;
  color: number;
  state: "here" | "away" | "lost";
  flow?: string;
  since?: number;
};

/** Group server-filtered participants by stable actor identity and attach each actor's color. */
export function buildPresence(
  selfActor: string,
  currentFlow: string | null,
  participants: readonly ServerParticipant[],
): HubPresence[] {
  const colors = new Map<string, number>();
  for (const p of participants) {
    if (!colors.has(p.actor)) colors.set(p.actor, p.color);
  }
  const input: Participant[] = participants.map((p) => ({
    actor: p.actor,
    name: p.name,
    documents: p.documents,
    online: p.online,
    lostAt: p.lostAt,
  }));
  return groupPeople({ actor: selfActor, document: currentFlow }, input, () => true).map(({ document, ...p }) => ({
    ...p,
    color: colors.get(p.actor) ?? 1,
    ...(document ? { flow: document } : {}),
  }));
}

export function formatPlace(state: "here" | "away" | "lost", flow?: string, since?: number): string {
  const where = flow ?? "In the hub";
  if (state !== "lost") return where;
  const at = since ? ` since ${new Date(since).toLocaleTimeString([], { hour: "2-digit", minute: "2-digit" })}` : "";
  return `Disconnected${at} · ${where}`;
}

export type PresenceDisc = {
  actor: string;
  flow?: string;
  place: string;
  disc: FilePerson & { id: string };
};

export function presenceDiscs(people: readonly HubPresence[]): PresenceDisc[] {
  const others = people.map((p) => p.name);
  return people.map(({ actor, name, color, state, flow, since }) => {
    const place = formatPlace(state, flow, since);
    return {
      actor,
      flow,
      place,
      disc: { id: actor, name, color, state, others, label: `${name} · ${place}` },
    };
  });
}

/** Adapt Simplicial transport rows to the kit's common local/shared People presentation. */
export function peopleMenuRows(people: readonly HubPresence[]): PeopleMenuRow[] {
  return presenceDiscs(people).map(({ actor, flow, place, disc }) => ({
    key: JSON.stringify([actor, flow ?? null, place]),
    personId: actor,
    disc,
    place,
    path: flow,
  }));
}

/** Deduplicate top-bar discs by stable actor ID (keeping namesakes distinct), max 4 visible + overflow count. */
export function barPresence(rows: readonly PresenceDisc[]): { visible: PresenceDisc[]; overflow: number } {
  const actors = [...new Set(rows.map((r) => r.actor))];
  const shown = actors.map((actor) => {
    const matches = rows.filter((r) => r.actor === actor);
    return matches.find((r) => r.disc.state === "here") ?? matches.find((r) => r.disc.state === "away") ?? matches[0];
  });
  return { visible: shown.slice(0, 4), overflow: Math.max(0, shown.length - 4) };
}

/** Map hub-relative file paths to FilePerson arrays for kit FileTree / HubFiles indicators. */
export function filePeopleMap(people: readonly HubPresence[]): Readonly<Record<string, readonly FilePerson[]>> {
  const rows = presenceDiscs(people);
  const byFile: Record<string, FilePerson[]> = Object.create(null);
  for (const row of rows) {
    if (!row.flow) continue;
    (byFile[row.flow] ??= []).push(row.disc);
  }
  return byFile;
}

/** Poll hub-wide presence while a hub workspace is open, and send clean leave on pagehide. */
export function useHubPresence({
  hub,
  flow,
  intervalMs = 1000,
}: {
  hub: string | undefined;
  flow: string | null;
  intervalMs?: number;
}) {
  const [snapshot, setSnapshot] = useState<{ hub: string; data: PresenceResponse }>();
  useEffect(() => {
    if (!hub) return;
    let alive = true;
    let timer: number;
    const run = async () => {
      try {
        const data = await postPresence(hub, { window: WINDOW_ID, flow, action: "heartbeat" });
        if (alive) setSnapshot(data ? { hub, data } : undefined);
      } catch {
        if (alive) setSnapshot(undefined);
      } finally {
        if (alive) timer = window.setTimeout(run, intervalMs);
      }
    };
    void run();
    return () => {
      alive = false;
      window.clearTimeout(timer);
    };
  }, [hub, flow, intervalMs]);
  useEffect(() => {
    if (!hub) return;
    const onHide = (e: PageTransitionEvent) => {
      if (!e.persisted) void postPresence(hub, { window: WINDOW_ID, action: "leave" }, true).catch(() => {});
    };
    window.addEventListener("pagehide", onHide);
    return () => window.removeEventListener("pagehide", onHide);
  }, [hub]);
  return snapshot && snapshot.hub === hub
    ? buildPresence(snapshot.data.self.actor, flow, snapshot.data.participants)
    : [];
}
