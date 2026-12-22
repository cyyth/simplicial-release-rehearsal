// ?open=<hub>:<path> shows a .pst's station page or opens a flow on its station.
// A bare path uses the served workspace; a whole path (the file manager's, with no folder open) makes its folder or hub
// the workspace first. Flow links survive a station switch.
import { isAbsolute } from "@paperboatlab/ui/workspace";
import { useEffect, useRef } from "react";
import {
  findStation,
  getWorkspace,
  readFlow,
  setWorkspace,
  rootOf,
  type OpenedFile,
  type Place,
  type Served,
  type Which,
} from "./hubs.ts";
import type { MessageId, Values } from "./messages.ts";
import type { StationFlow, StationFlow0 } from "./protocol.ts";
import { toSearch, type Opening } from "./stationLink.ts";

/** A file in no hub, named by its whole path: the server makes its folder (or the hub that holds it) the workspace. */
export const namesWholePath = (o: NonNullable<Opening["open"]>) => !o.hub && isAbsolute(o.path);

export function startupTarget(o: NonNullable<Opening["open"]>, workspace: Parameters<typeof rootOf>[0]) {
  const root = o.hub ? { hub: o.hub } : rootOf(workspace);
  if (!root) throw new Error("no folder open");
  const at = { ...root, path: o.path };
  return o.path.endsWith(".pst") ? { station: at } : { flow: at };
}

/** Whether the address's flow can open now: `null` not yet (or nothing to open); `first`, the window has no station
 *  of its own and goes to the flow's. Else the station's starter first: graph.load ends it (variables.load and
 *  station.load come before it), so no timer. */
export function openNow(
  a: Opening,
  s: { booted: boolean; engine: string; starter: unknown },
): { first: boolean } | null {
  const first = !a.station && !a.start && !a.nostation;
  return a.open && (a.nostation || first || (s.booted && s.engine && s.starter)) ? { first } : null;
}

/** The address once the flow is asked for: a reload doesn't ask again (unsaved work comes back as Restore); without a
 *  station, the flow stays in it (there is nothing else to show). */
export const afterOpen = (a: Opening, now: string) =>
  `?${toSearch({ station: a.station, nostation: !!a.nostation, ...(a.nostation ? { open: a.open } : {}) }, now)}`;

/** Open the address's flow (`address`) once, when it can: `take` opens it on this window's station (`use`, `auto`,
 *  `started` as stationLink.ts says), `switchTo` goes to its own; `setWs`: the workspace as the server has it now;
 *  `done`: it has been asked for (the Start page may show); `failed`: say an error. */
export function useOpenOnStart(
  address: Opening,
  s: { booted: boolean; engine: string; starter: unknown },
  {
    setWs,
    take,
    switchTo,
    done,
    failed,
  }: {
    setWs: (ws: Served["workspace"]) => void;
    take: (
      doc: StationFlow | StationFlow0,
      at: OpenedFile,
      use?: boolean,
      auto?: boolean,
      started?: boolean,
    ) => Promise<unknown>;
    switchTo: (to: Place | Which, open: OpenedFile | null, o?: { use?: boolean }) => Promise<boolean>;
    done: () => void;
    failed: (id: MessageId, err: unknown, params?: Values) => void;
  },
) {
  const opening = useRef(false);
  useEffect(() => {
    const o = address.open;
    const now = openNow(address, s);
    if (!o || opening.current || !now) return;
    opening.current = true;
    void (async () => {
      try {
        let served = await getWorkspace();
        let target = o;
        if (namesWholePath(o)) {
          served = await setWorkspace({ file: o.path });
          if (served.path !== undefined) target = { path: served.path };
        }
        setWs(served.workspace);
        const { station, flow } = startupTarget(target, served.workspace);
        if (station) {
          if (await switchTo(station, null)) return;
        } else {
          if (now.first) {
            const f = await findStation(flow);
            // The flow's own station: take it whatever it names. The page reloads there.
            if ("found" in f && (await switchTo(f.found, flow, { use: true }))) return;
          }
          // Auto once: after the switch a mismatch asks instead of looping.
          await take(await readFlow(flow, flow.path), flow, address.use, !address.start, !!address.start);
        }
      } catch (e) {
        failed("simplicial.msg.not-opened", e, { name: o.path });
      }
      done();
      window.history.replaceState(window.history.state, "", afterOpen(address, location.search));
    })();
  }, [s.booted, s.engine, s.starter]); // eslint-disable-line react-hooks/exhaustive-deps -- once
}
