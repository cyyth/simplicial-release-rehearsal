// The window on another station: the page loads itself again on it (started first when it isn't running), the flow to
// open on it in the address (stationLink.ts's toSearch); an example's window on its folder's station; a flow opened
// without a station.
import { baseName, reloadAt } from "@paperboatlab/ui/workspace";
import {
  APP_BASE,
  GUEST,
  findStation,
  listedAt,
  listHub,
  rootOf,
  startStation,
  type OpenedFile,
  type Place,
  type Which,
} from "./hubs.ts";
import type { MessageId, Values } from "./messages.ts";
import { startOf, toSearch } from "./stationLink.ts";

/** The ways the window goes to another station; `failed`: say an error as a toast. */
export function stationSwitch(
  failed: (id: MessageId, err: unknown, params?: Values) => void,
  beginOpening?: () => () => void,
) {
  /** Open the page on another station (started first when it isn't running), the flow to open on it in the address. */
  const switchTo = async (
    to: Place | Which,
    open: OpenedFile | null,
    o: { use?: boolean; tab?: Window | null; sha256?: string } = {},
  ) => {
    const start = "where" in to ? startOf(to, rootOf(open)) : to;
    const finish = o.tab ? undefined : beginOpening?.();
    let navigating = false;
    try {
      let station: string;
      if ("where" in to && to.port) {
        station = GUEST ? `${APP_BASE}/ws/station/${to.port}` : (to.ws ?? `ws://localhost:${to.port}`);
      } else {
        if (!start)
          throw new Error(
            GUEST
              ? "This station has no visible .pst package in the hub. Choose a package from Files or Open .pst."
              : "This station has no .pst or station folder to start. Choose a station from the desktop picker.",
          );
        const digest = GUEST ? ("where" in to ? to.sha256 : o.sha256) : undefined;
        const started = await startStation(start, digest);
        station = GUEST ? `${APP_BASE}/ws/station/${started.port}` : (started.ws ?? `ws://localhost:${started.port}`);
      }
      const search = toSearch(
        {
          station,
          open: open ? { hub: open.hub, path: open.path } : undefined,
          use: o.use,
          start: start ?? undefined,
        },
        location.search,
      );
      if (o.tab) o.tab.location.href = `${location.pathname}?${search}`;
      else {
        reloadAt(`${location.pathname}?${search}${location.hash}`); // a morph's way back kept (QA of Morph mode, B1)
        navigating = true;
      }
      return true;
    } catch (e) {
      o.tab?.close();
      failed("simplicial.msg.station-not-started", e, { station: "name" in to && to.name ? to.name : "the station" });
      return false;
    } finally {
      if (!navigating) finish?.();
    }
  };
  /** An example's window: the station of its folder `at`, the one running if there is one (findStation, as a .psf's). */
  const openExampleStation = async (at: string) => {
    const root = { folder: at.replace(/[\\/][^\\/]+[\\/]*$/, "") || "/" },
      path = baseName(at);
    const st = await listHub(root).then(
      () => listedAt(root, path)?.station,
      () => undefined,
    );
    const f = st?.name ? await findStation({ ...root, name: st.name, version: st.version }).catch(() => null) : null;
    const running = f && "found" in f && f.found.port ? f.found : null;
    return switchTo(running ?? { ...root, path }, null);
  };
  /** Open the flow without a station: read only, its blocks lost blocks, nothing runs. */
  const without = (at: OpenedFile) =>
    reloadAt(
      `${location.pathname}?${toSearch({ open: { hub: at.hub, path: at.path }, nostation: true }, location.search)}${location.hash}`,
    );
  return { switchTo, openExampleStation, without };
}
