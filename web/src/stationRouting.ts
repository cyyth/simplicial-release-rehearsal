export type StartedStation = { port: number; url?: string; ws?: string };

/** The shared gateway pins a start to the exact package row Simplicial resolved moments earlier. */
export function sharedStationStartUrl(hub: string, path: string, sha256: string): string {
  return `/__paperboat/station/start?${new URLSearchParams({ hub, path, sha256 })}`;
}

/** Shared gateways return only their authorized station port; desktop keeps the full local start response. */
export function parseStartedStation(value: unknown, shared: boolean): StartedStation {
  if (!value || typeof value !== "object" || Array.isArray(value))
    throw new Error("The station start returned an invalid response.");
  const response = value as Record<string, unknown>;
  const { port, url, ws } = response;
  if (typeof port !== "number" || !Number.isInteger(port) || port < 1 || port > 65535)
    throw new Error("The station start returned an invalid port.");
  if (shared) return { port };
  if (typeof url !== "string" || (ws !== undefined && typeof ws !== "string"))
    throw new Error("The station start returned an invalid address.");
  return { port, url, ...(typeof ws === "string" ? { ws } : {}) };
}
