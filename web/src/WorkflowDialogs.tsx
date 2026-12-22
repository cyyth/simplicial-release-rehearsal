// The workflow's dialogs (state/workflow.ts holds which is open): our pickers over a hub (Find the station…, Open
// file…, Save as…), Open's asks (Open from where, Connect to a hub, a typed folder or file, Copy to), Make a package and
// the folder it asks for, and the offer of an example of a package you don't have. Each does what the page's workflow
// says (App.tsx), handed in.
import { ExampleOffer, HelpScope, type ExampleOfferAdapter, type useToasts } from "@paperboatlab/ui";
import type { FileEntry } from "@paperboatlab/ui/files";
import { ConnectHub, OpenFile, SaveFile, type Hub } from "@paperboatlab/ui/hub";
import { AskOpen, shell, TypedPath, type Workspace } from "@paperboatlab/ui/workspace";
import type { RefObject } from "react";
import { HELP } from "./docs.ts";
import type { Offer } from "./exampleOffer.ts";
import { listHub, rootOf, type HubEntry, type OpenedFile, type Root } from "./hubs.ts";
import { MakePackage } from "./MakePackage.tsx";
import { useWorkflow } from "./state/page.tsx";
import type { Picked } from "./importFlow.ts";
import { named } from "./stationLink.ts";

/** The picker's preview of a flow or a station: its station, and where the flow points to it. */
const describe = (e: FileEntry) => {
  const st = (e as HubEntry).station;
  return (
    st && (
      <dl className="facts">
        <dt>station</dt>
        <dd>{named(st)}</dd>
        {st.path && (
          <>
            <dt>at</dt>
            <dd>{st.path}</dd>
          </>
        )}
      </dl>
    )
  );
};

/** `ws`, `wsHub`: the workspace, and its hub if it is one; `hubs`, `hubOf`, `opening`: the hubs known, one by id, and
 *  the folder or hub on its way; `finding`: the flow Find the station… is for (its hub is where it looks); `saveName`: Save as…'s name; `apps`:
 *  the apps' labels; `notes`: the toasts; the rest, what each dialog's answer does. */
export function WorkflowDialogs(p: {
  ws: Workspace | null;
  wsHub: Hub | undefined;
  hubs: Hub[];
  hubOf: (id: string) => Hub;
  opening: Parameters<typeof ConnectHub>[0]["opening"];
  finding: RefObject<{ at: OpenedFile } | null>;
  foundIt: (root: Root, path: string) => void;
  openIn: (root: Root, path: string) => Promise<unknown>;
  saveName: string;
  saveIn: (root: Root, path: string) => Promise<unknown>;
  /** The flow Import a flow… picked, waiting for the hub's Save as picker: where it goes, and what saving it does. */
  importing: Picked | null;
  importIn: (root: Root, path: string) => Promise<unknown>;
  closeImport: () => void;
  openLocal: () => Promise<unknown>;
  newHub: () => void;
  connect: (id: string, thenOpen?: boolean) => void;
  workInFolder: (path: string) => void;
  apps: Record<string, string>;
  notes: ReturnType<typeof useToasts>;
  offer: Offer | null;
  exampleOfferAdapter: (o: Offer) => ExampleOfferAdapter;
  offerKey: (o: Offer) => string;
  closeOffer: () => void;
  copyTo: (to: string) => void;
  openPath: (path: string) => void;
}) {
  const { filePick, ask, openTypes, askFolder, making } = useWorkflow();
  const { setFilePick, setAsk, setAskFolder, setMaking } = useWorkflow();
  const { ws, wsHub, hubs, finding, offer } = p;
  const pickFolder = (title: string): Promise<string | null> => {
    const sh = shell();
    return sh ? sh.pickFolder(title) : new Promise((done) => setAskFolder({ title, done }));
  };
  return (
    <>
      {filePick === "find" && finding.current?.at.hub && (
        <HelpScope id={HELP["find-station"]}>
          <OpenFile
            what="its station"
            types={["pst"]}
            hub={p.hubOf(finding.current.at.hub)}
            list={() => listHub({ hub: finding.current!.at.hub! })}
            onOpen={(path) => p.foundIt({ hub: finding.current!.at.hub! }, path)}
            onClose={() => setFilePick(null)}
          />
        </HelpScope>
      )}
      {filePick === "open" && wsHub && (
        <HelpScope id={HELP["open-from-hub"]}>
          <OpenFile
            what={openTypes.includes("psf") ? "a flow or a station" : "a station"}
            types={openTypes}
            hub={wsHub}
            list={() => listHub({ hub: wsHub.id })}
            describe={describe}
            byParent={{ label: "By station", orphans: "No station" }}
            onOpen={(path) => void p.openIn({ hub: wsHub.id }, path)}
            onClose={() => setFilePick(null)}
          />
        </HelpScope>
      )}
      {filePick === "save" && wsHub && (
        <HelpScope id={HELP["save-to-hub"]}>
          <SaveFile
            what="the flow"
            types={["psf"]}
            hub={wsHub}
            list={() => listHub({ hub: wsHub.id })}
            name={p.saveName}
            onSave={(path) => void p.saveIn({ hub: wsHub.id }, path)}
            onClose={() => setFilePick(null)}
          />
        </HelpScope>
      )}
      {filePick === "import" && wsHub && p.importing && (
        <HelpScope id={HELP["import-flow"]}>
          <SaveFile
            what="the flow"
            types={["psf"]}
            hub={wsHub}
            list={() => listHub({ hub: wsHub.id })}
            name={p.importing.name}
            onSave={(path) => void p.importIn({ hub: wsHub.id }, path)}
            onClose={p.closeImport}
          />
        </HelpScope>
      )}
      {ask === "open" && (
        <HelpScope id={HELP.open}>
          <AskOpen
            what={openTypes.includes("psf") ? "a flow or a station" : "a station"}
            types={openTypes}
            hubs={hubs.length}
            onLocal={() => {
              setAsk(null);
              void p.openLocal();
            }}
            onConnect={() => setAsk("connect-open")}
            onClose={() => setAsk(null)}
          />
        </HelpScope>
      )}
      {(ask === "connect" || ask === "connect-open") && (
        <HelpScope id={HELP["connect-hub"]}>
          <ConnectHub
            app="Simplicial"
            hubs={hubs}
            opening={p.opening}
            onNew={p.newHub}
            onClose={() => setAsk(null)}
            onConnect={(id) => {
              setAsk(null);
              p.connect(id, ask === "connect-open");
            }}
          />
        </HelpScope>
      )}
      {ask === "folder" && (
        <HelpScope id={HELP["open-folder"]}>
          <TypedPath
            title="Open folder"
            initial={ws?.kind === "folder" ? ws.root : ""}
            onClose={() => setAsk(null)}
            onOpen={(path) => {
              setAsk(null);
              p.workInFolder(path);
            }}
          />
        </HelpScope>
      )}
      {making && ws && rootOf(ws) && (
        <HelpScope id={HELP["make-package"]}>
          <MakePackage
            paths={making}
            root={rootOf(ws)!}
            rootPath={ws.root}
            hub={ws.kind === "hub" ? ws.name : undefined}
            apps={p.apps}
            show={p.notes.show}
            pickFolder={pickFolder}
            onClose={() => setMaking(null)}
          />
        </HelpScope>
      )}
      {askFolder && (
        <HelpScope id={HELP["choose-folder"]}>
          <TypedPath
            title={askFolder.title}
            onClose={() => {
              askFolder.done(null);
              setAskFolder(null);
            }}
            onOpen={(path) => {
              askFolder.done(path);
              setAskFolder(null);
            }}
          />
        </HelpScope>
      )}
      {offer && (
        <HelpScope id={HELP["example-offer"]}>
          <ExampleOffer
            key={p.offerKey(offer)}
            name={offer.name}
            pkg={offer.pkg}
            version={offer.version}
            index={offer.index}
            adds={offer.adds}
            adapter={p.exampleOfferAdapter(offer)}
            onClose={p.closeOffer}
          />
        </HelpScope>
      )}
      {ask === "copy-to" && (
        <HelpScope id={HELP["copy-example"]}>
          <TypedPath
            title="Copy the example to"
            onClose={() => setAsk(null)}
            onOpen={(path) => {
              setAsk(null);
              p.copyTo(path);
            }}
          />
        </HelpScope>
      )}
      {ask === "file" && (
        <HelpScope id={HELP["open-file"]}>
          <TypedPath
            title="Open a local file"
            what="file"
            initial={ws?.kind === "folder" ? `${ws.root}/` : ""}
            onClose={() => setAsk(null)}
            onOpen={(path) => {
              setAsk(null);
              p.openPath(path);
            }}
          />
        </HelpScope>
      )}
    </>
  );
}
