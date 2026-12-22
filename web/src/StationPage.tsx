// The station page (owner's choice, 21 December 2026, mockups b2-*): what the window shows while it has a station and no
// flow is in front. It names the station, offers Choose a station… and Open .pst…, New blank flow, what the station
// provides, and the flows of the open folder or hub that are on it, newest first; it takes over the Start page's keys
// (Open folder…, Open file…, Connect to a hub…) and its recent lists. With a hub open it also imports a flow from
// outside. App.tsx supplies what it reads and does what it asks: this is the drawing, on the kit's Start classes.
import { Icon, Key, Spinner, Tag } from "@paperboatlab/ui";
import { fileIconFor } from "@paperboatlab/ui/files";
import { HubMark } from "@paperboatlab/ui/hub";
import {
  baseName,
  isOpening,
  recentFor,
  tilde,
  when,
  type Opening,
  type RecentEntry,
} from "@paperboatlab/ui/workspace";
import { useRef } from "react";
import { HELP } from "./docs.ts";
import type { FlowItem, Provided } from "./stationPage.ts";

const glyph = (path: string, kind: "file" | "folder") => {
  const { icon, tone } = fileIconFor(path, kind);
  return (
    <span className="ws-glyph" style={{ color: `var(--file-${tone})` }}>
      <Icon name={icon} />
    </span>
  );
};

export type StationPageProps = {
  /** The station's name, and its version when it has one. */
  name: string;
  version?: string;
  /** Under the name: the package's path (`package`), or what the station is. */
  line: string;
  package: boolean;
  provides: Provided[];
  /** The flows of the open folder or hub on this station; null while none is open, undefined while they are read. */
  flows: FlowItem[] | null | undefined;
  /** A hub is open: a flow can be imported into it. */
  hub: boolean;
  /** Only a Paperboat-hubs-aware desktop lists hubs: Connect to a hub… shows when some are known. */
  hubs: boolean;
  recent: readonly RecentEntry[];
  home?: string;
  opening?: Opening | null;
  /** The Start page's clock, seconds since 1970. */
  now?: number;
  onChooseStation: () => void;
  onOpenPst: () => void;
  onNew: () => void;
  onFlow: (flow: FlowItem) => void;
  /** A .psf was picked for Import a flow…. */
  onImport: (file: File) => void;
  onOpenFolder: () => void;
  onOpenFile: () => void;
  onConnect: () => void;
  onRecent: (entry: RecentEntry) => void;
};

export function StationPage(p: StationPageProps) {
  const picker = useRef<HTMLInputElement>(null);
  const now = p.now ?? Date.now() / 1000;
  const busy = !!p.opening && !p.opening.error;
  const shown = recentFor({ version: 1, recent: [...p.recent] }, "simplicial", { hubs: p.hubs });
  const row = (e: RecentEntry) => (
    <button
      key={`${e.kind}:${e.path}`}
      type="button"
      className={`start-rec${isOpening(p.opening, e) ? " opening" : ""}`}
      title={e.path}
      disabled={busy}
      aria-busy={(isOpening(p.opening, e) && busy) || undefined}
      onClick={() => p.onRecent(e)}
    >
      {isOpening(p.opening, e) && busy ? (
        <Spinner size={16} />
      ) : e.kind === "hub" ? (
        <HubMark />
      ) : (
        glyph(e.path, e.kind === "folder" ? "folder" : "file")
      )}
      <span>
        <b>{baseName(e.path)}</b>
        <small
          className={isOpening(p.opening, e) && p.opening?.error ? "bad" : undefined}
          role={isOpening(p.opening, e) && p.opening?.error ? "alert" : undefined}
        >
          {(isOpening(p.opening, e) && p.opening?.error) || tilde(e.path, p.home)}
        </small>
      </span>
      <em>{when(e.at, now)}</em>
    </button>
  );
  const group = (title: string, rows: RecentEntry[], side = "") =>
    rows.length > 0 && (
      <div className="start-group">
        <div className="start-glab">
          {title}
          {side && <span>{side}</span>}
        </div>
        {rows.map(row)}
      </div>
    );
  const none = !shown.folders.length && !shown.hubs.length && !shown.files.length;
  return (
    <section className="panel start-card" data-help={HELP.start} aria-label={`${p.name}, the station`}>
      <div className="start-page station-page">
        <div>
          <h2 dir="auto" title={p.name}>
            {p.name} {p.version && <Tag>{p.version}</Tag>}
          </h2>
          <p className={`station-where${p.package ? " mono" : ""}`} title={p.line}>
            <Icon name={p.package ? "file-zip" : "a-station"} size={14} />
            <span>{p.line}</span>
          </p>
          <div className="station-keys">
            <Key size="sm" icon="a-station" onClick={p.onChooseStation} disabled={busy}>
              Choose a station…
            </Key>
            <Key size="sm" icon="file-zip" onClick={p.onOpenPst} disabled={busy}>
              Open .pst…
            </Key>
          </div>
          <div className="start-acts">
            <Key kind="primary" icon="new-file" shortcut="Ctrl N" onClick={p.onNew} disabled={busy}>
              New blank flow
            </Key>
          </div>
          {p.provides.map((g, i) => (
            <div key={g.label} className={`start-group${i === 0 ? " station-provides" : ""}`}>
              <div className="start-glab">
                {g.label}
                <span>{g.items.length + g.more}</span>
              </div>
              <div className="station-tags" role="list" aria-label={g.label}>
                {g.items.map((item) => (
                  <span key={item} role="listitem">
                    <Tag>{item}</Tag>
                  </span>
                ))}
                {g.more > 0 && (
                  <span role="listitem">
                    <Tag>+{g.more}</Tag>
                  </span>
                )}
              </div>
            </div>
          ))}
          <div className="start-group station-open">
            <div className="start-glab">Open</div>
            <div className="station-keys">
              <Key size="sm" kind="quiet" icon="folder-opened" onClick={p.onOpenFolder} disabled={busy}>
                Open folder…
              </Key>
              <Key size="sm" kind="quiet" icon="file" onClick={p.onOpenFile} disabled={busy}>
                Open file…
              </Key>
              {p.hubs && (
                <Key size="sm" kind="quiet" onClick={p.onConnect} disabled={busy}>
                  <HubMark />
                  Connect to a hub…
                </Key>
              )}
            </div>
          </div>
        </div>
        <div className="start-recent">
          <div className="start-group">
            <div className="station-flowhead">
              <div className="start-glab">
                Flows on {p.name}
                <span>{p.flows?.length ? `${p.flows.length}, newest first` : ""}</span>
              </div>
              {p.hub && (
                <>
                  <Key size="sm" onClick={() => picker.current?.click()} disabled={busy}>
                    Import a flow…
                  </Key>
                  <input
                    ref={picker}
                    type="file"
                    accept=".psf"
                    hidden
                    tabIndex={-1}
                    aria-label="Flow file to import"
                    onChange={(e) => {
                      const file = e.currentTarget.files?.[0];
                      e.currentTarget.value = ""; // the same file can be picked again
                      if (file) p.onImport(file);
                    }}
                  />
                </>
              )}
            </div>
            {p.flows === undefined ? null : p.flows === null ? (
              <p className="start-none">Open a folder or a hub to see the flows saved on {p.name}.</p>
            ) : p.flows.length ? (
              p.flows.map((f) => (
                <button
                  key={f.path}
                  type="button"
                  className="start-rec"
                  title={f.path}
                  disabled={busy}
                  onClick={() => p.onFlow(f)}
                >
                  {glyph(f.path, "file")}
                  <span>
                    <b>{f.name}</b>
                    <small>{f.path}</small>
                  </span>
                  <em className="station-end">
                    {f.open && <Tag>Open</Tag>}
                    {f.at !== undefined && when(f.at, now)}
                  </em>
                </button>
              ))
            ) : (
              <p className="start-none">No flow here uses {p.name} yet.</p>
            )}
          </div>
          {p.opening?.error && !shown.folders.concat(shown.hubs, shown.files).some((e) => isOpening(p.opening, e)) && (
            <div className="start-opening bad" role="alert">
              <Icon name="error" size={16} />
              <span>
                <b>Couldn't open {p.opening.name}</b>
                <small>{p.opening.error}</small>
              </span>
            </div>
          )}
          {busy && p.opening?.detail && (
            <div className="start-more" role="status">
              <span>{p.opening.detail}</span>
              {p.opening.onCancel && (
                <Key size="sm" kind="quiet" onClick={p.opening.onCancel}>
                  Cancel
                </Key>
              )}
            </div>
          )}
          {none ? (
            <p className="start-none">Nothing opened yet: what you open shows here.</p>
          ) : (
            <>
              {group("Folders", shown.folders)}
              {group("Hubs", shown.hubs, "Malachite")}
              {group("Files", shown.files)}
            </>
          )}
        </div>
      </div>
    </section>
  );
}
