// What the engine says of itself (Podman starting, failed, its machine missing: paperboat#663): the station passes
// paperboatd's events on as `engine.event`, to every page; the kit's useEngineNotices says each once. Here: the station's
// messages as that hook hears them, and the key that makes Podman's machine (`engine.machine`), never made without it.
import type { ClientMsg, ServerMsg } from "./protocol.ts";

type Subscribe = (listen: (m: ServerMsg) => void) => () => void;

/** The station's `engine.event`s as the kit's hook reads a server's events: `{type: "runtime", event}`. */
export const engineListen =
  (subscribe: Subscribe) =>
  (on: (msg: unknown) => void): (() => void) =>
    subscribe((m) => {
      if (m.type === "engine.event") on({ type: "runtime", event: m.event });
    });

/** Makes Podman's machine: asks the station, which runs `paperboat runtime machine init`; ends with its `machine.done`
 *  (its lines before come to the hook as `machine.progress`). Rejects with the command's words when it failed. */
export function makeMachine(subscribe: Subscribe, send: (m: ClientMsg) => void): Promise<void> {
  return new Promise((resolve, reject) => {
    const stop = subscribe((m) => {
      if (m.type !== "engine.event" || m.event.event !== "machine.done") return;
      stop();
      if (m.event.ok === true) resolve();
      else
        reject(
          new Error(typeof m.event.error === "string" && m.event.error ? m.event.error : "the machine wasn't made"),
        );
    });
    send({ type: "engine.machine" });
  });
}
