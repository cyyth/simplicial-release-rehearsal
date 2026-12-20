// What the splash says while the window waits for its station (E6): installing toolkits, the start failed, or
// connecting (again). Pure; web/test/splash.test.ts runs it.
import type { Status } from "./hubs.ts";

/** Names in words: "a", "a and b", "a, b and c". */
export const words = (names: string[]) =>
  names.length < 2 ? names.join("") : `${names.slice(0, -1).join(", ")} and ${names.at(-1)}`;

/** The splash's line and the detail under it. `installing`: the toolkits being installed; `stage`: the install's;
 *  `failed`: the station's start, failed; `retrying`: the first try found no station; `url`: the station's. */
export function splashWords(at: {
  installing: string[] | null;
  stage?: string;
  failed: Status | null;
  retrying: boolean;
  url: string;
}): { say: string; detail: string } {
  const { installing, failed } = at;
  if (installing)
    return {
      say: `Installing the ${words(installing)} toolkit${installing.length > 1 ? "s" : ""}`,
      detail: `Built once, then the station starts${at.stage ? ` · ${at.stage}` : ""}`,
    };
  if (failed) return { say: `${failed.name} didn't start`, detail: failed.error ?? "see the log" };
  if (at.stage === "podman") return { say: "Starting Podman", detail: at.url };
  if (at.stage === "connecting" || at.stage === "waiting") return { say: "Connecting to the station", detail: at.url };
  if (at.stage?.startsWith("runtime:")) {
    const id = at.stage.slice("runtime:".length);
    const [runtime, version] = id.split("@", 2);
    const name = runtime === "python" ? "Python" : runtime === "julia" ? "Julia" : runtime;
    return { say: version ? `Starting ${name} ${version}` : `Starting the ${name} runtime`, detail: at.url };
  }
  if (at.retrying) return { say: "Waiting for the station", detail: `${at.url} · retrying` };
  return { say: "Connecting to the station", detail: at.url };
}
