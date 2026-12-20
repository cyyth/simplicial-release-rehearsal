// E6: while the window waits for its station, what the station's start says (`/__paperboat/status`, polled each
// second): failed, and why; the toolkits it failed for; the page server installing them (#136).
import { useEffect, useState } from "react";
import { installMissing, type Status, stationStatus } from "./hubs.ts";

/** The start of the station on `port`, watched while `watch` holds. */
export function useStationStart(port: number, watch: boolean) {
  const [failed, setFailed] = useState<Status | null>(null);
  // the toolkits the wait screen's Install asks for, until the server answers
  const [asked, setAsked] = useState<string[] | null>(null);
  // the page server installing them: its start record
  const [install, setInstall] = useState<Status | null>(null);
  // the current stage of a station start
  const [starting, setStarting] = useState<Status | null>(null);
  useEffect(() => {
    if (!watch) {
      setFailed(null);
      setAsked(null);
      setInstall(null);
      setStarting(null);
      return;
    }
    let live = true;
    const check = () =>
      void stationStatus().then(
        (all) => {
          if (!live) return;
          const s = all.find((x) => x.port === port);
          setFailed(s?.state === "failed" ? s : null);
          setInstall(s?.state === "installing" ? s : null);
          setStarting(s?.state === "starting" ? s : null);
        },
        () => {
          if (!live) return;
          setFailed(null);
          setInstall(null);
          setStarting(null);
        },
      );
    check();
    const t = window.setInterval(check, 1000);
    return () => {
      live = false;
      window.clearInterval(t);
    };
  }, [watch, port]);
  const needs = failed?.missing?.length ? failed.missing : null;
  return {
    /** The start, failed. */
    failed,
    /** The toolkits being installed, if any; and the install's stage. */
    installing: install?.missing ?? asked,
    stage: starting?.stage ?? install?.stage,
    /** The optional toolkits the start failed for, not installed: Install offers them. */
    needs,
    /** Install them, then start the station again; the install answers at once and goes on in the background, its
     *  status saying how it goes. `onError`: it couldn't. */
    installNeeds: (onError: (e: unknown) => void) => {
      if (!needs) return;
      setAsked(needs);
      void installMissing(port)
        .then(() => setFailed(null), onError)
        .finally(() => setAsked(null));
    },
  };
}
