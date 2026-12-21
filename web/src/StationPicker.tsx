// Choose a station (a window in the centre): over the splash while no station answers, and from File any time. Desktop
// lists recent and local answers; a shared page lists only the hub-approved stations supplied by its server.
import { useEffect, useState } from "react";
import { Dialog, Key } from "@paperboatlab/ui";
import { baseName } from "@paperboatlab/ui/workspace";
import { GUEST, listHub, runningStations } from "./hubs.ts";
import { say } from "./messages.ts";
import {
  candidates,
  othersScratchpad,
  probe,
  recent,
  sharedPackageChoices,
  sharedStationChoices,
  toAddress,
  type Found,
} from "./stations.ts";
import { HELP } from "./docs.ts";

export function StationPicker({
  current,
  hub,
  connected,
  wait,
  onClose,
  onStation,
  onAddress,
  onOpenPst,
  recentPst = [],
  onRecent,
}: {
  /** The station this page is on, or trying. */
  current: string;
  /** The shared hub whose visible station packages can be started. */
  hub?: string;
  /** The hello-confirmed shared scratchpad, when the older gateway cannot list stations. */
  connected?: Found;
  /** No station yet: it can't be closed. */
  wait?: boolean;
  onClose: () => void;
  /** Select one of the stations returned by this page's server, under the normal unsaved guard. */
  onStation: (station: Found) => void;
  /** Open a typed address on desktop, under the normal unsaved guard. */
  onAddress: (url: string) => void;
  /** Open .pst…: the app's Open file…, stations only. */
  onOpenPst?: () => void;
  /** The .pst files opened lately (their paths), most recent first, and opening one. */
  recentPst?: string[];
  onRecent?: (path: string) => void;
}) {
  const [round, setRound] = useState(0);
  const { found, others, looking } = useStations(true, round, current, connected, hub);
  const [typed, setTyped] = useState("");
  const address = toAddress(typed);

  return (
    <Dialog
      help={HELP["choose-station"]}
      title="Choose a station"
      wait={wait}
      className="stations-window"
      onClose={() => {
        if (!wait) onClose();
      }}
      actions={
        <>
          <Key kind="quiet" busy={looking} disabled={looking} onClick={() => setRound((r) => r + 1)}>
            Look again
          </Key>
          {onOpenPst && (
            <Key kind="quiet" onClick={onOpenPst}>
              Open .pst…
            </Key>
          )}
          <span className="grow" />
          {!wait && <Key onClick={onClose}>Cancel</Key>}
        </>
      }
    >
      <p>
        {GUEST
          ? "The stations available to this hub."
          : wait
            ? `Nothing answers at ${current}. Choose a station, or give its address.`
            : "The stations on this machine, and the ones you used."}
      </p>
      <div className="stations-list" role="listbox" aria-label="Stations" aria-busy={looking}>
        {found.map((f) => (
          <button
            key={f.url ?? `package:${f.path}`}
            type="button"
            role="option"
            aria-selected={!!f.url && f.url === current}
            className="stations-row"
            onClick={() => onStation(f)}
          >
            <span className="stations-name">
              {f.name}
              {f.version ? ` ${f.version}` : ""}
            </span>
            <span className="stations-url">{f.path ?? f.url?.replace(/^ws:\/\//, "")}</span>
            {f.url === current && <span className="tag">this page</span>}
          </button>
        ))}
        {onRecent &&
          recentPst.map((p) => (
            <button
              key={p}
              type="button"
              role="option"
              aria-selected={false}
              className="stations-row"
              title={p}
              onClick={() => onRecent(p)}
            >
              <span className="stations-name">{baseName(p)}</span>
              <span className="stations-url">.pst, opened lately</span>
            </button>
          ))}
        {looking ? (
          <span className="stations-note">{GUEST ? "Loading available stations" : "Looking on this machine"}</span>
        ) : (
          !found.length &&
          !others.length && (
            <span className="stations-note">
              {GUEST
                ? "No station is available to this hub."
                : "No station answers on this machine (ports 51301–51312)"}
            </span>
          )
        )}
        {others.map((port) => (
          <span key={port} className="stations-note">
            {say("simplicial.msg.other-scratchpad", { port, file: "" }).title}
          </span>
        ))}
      </div>
      {!GUEST && (
        <form
          className="stations-addr"
          onSubmit={(e) => {
            e.preventDefault();
            if (address) onAddress(address);
          }}
        >
          <label className="well">
            <input
              aria-label="Station address"
              placeholder="Address: 51302, host:51302, ws://host:51302"
              spellCheck={false}
              value={typed}
              onChange={(e) => setTyped(e.target.value)}
            />
          </label>
          <Key
            kind="primary"
            type="submit"
            disabled={!address}
            title={address ? `Open ${address}` : "Give a port, host:port or a ws:// address"}
          >
            Open
          </Key>
        </form>
      )}
    </Dialog>
  );
}

/** Stations while `active`: shared pages use the hub catalogue; desktop probes recent and local addresses. A new `round`
 *  looks again. `others` is the desktop scratchpad notice (#574). */
export function useStations(
  active: boolean,
  round = 0,
  current?: string,
  connected?: Found,
  hub?: string,
): { found: Found[]; others: string[]; looking: boolean } {
  const [found, setFound] = useState<Found[]>([]);
  const [others, setOthers] = useState<string[]>([]);
  const [looking, setLooking] = useState(active);
  useEffect(() => {
    void round; // The Look again counter intentionally restarts this effect.
    if (!active) return;
    let live = true;
    setFound([]);
    setOthers([]);
    setLooking(true);
    if (GUEST) {
      void Promise.all([runningStations(), hub ? listHub({ hub }).catch(() => []) : Promise.resolve([])]).then(
        ([running, rows]) => {
          if (!live) return;
          const found = sharedStationChoices(running, connected);
          const packages = sharedPackageChoices(rows, found);
          setFound([...found, ...packages]);
          setLooking(false);
        },
      );
      return () => {
        live = false;
      };
    }
    const all = candidates(current ? [current, ...recent()] : recent());
    const running = runningStations();
    void Promise.all(
      all.map(async (u) => {
        const f = await probe(u);
        const other = !!f && u !== current && othersScratchpad(f, await running);
        if (!f || !live) return;
        if (other) setOthers((l) => [...new Set([...l, u.slice(u.lastIndexOf(":") + 1)])]);
        else setFound((l) => [...l, f].sort((a, b) => all.indexOf(a.url ?? "") - all.indexOf(b.url ?? "")));
      }),
    ).then(() => {
      if (live) setLooking(false);
    });
    return () => {
      live = false;
    };
  }, [active, round, current, connected, hub]);
  return { found, others, looking };
}
