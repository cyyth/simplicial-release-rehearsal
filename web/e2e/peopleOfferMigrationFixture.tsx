import { useRef, useState } from "react";
import { createRoot } from "react-dom/client";
import { ExampleOffer } from "@paperboatlab/ui";
import { HubPeople } from "@paperboatlab/ui/workspace";
import { People } from "../src/People.tsx";
import { useExampleOffer } from "../src/exampleOffer.ts";

const moment = Date.now();
const localPeople = [
  { actor: "actor-a", name: "Alex", color: 1, state: "here" as const, flow: "here.psf" },
  { actor: "actor-a", name: "Alex", color: 1, state: "away" as const, flow: "later.psf" },
  { actor: "actor-b", name: "Alex", color: 2, state: "lost" as const, since: moment },
  { actor: "actor-c", name: "Casey", color: 3, state: "here" as const, flow: "gamma.psf" },
  { actor: "actor-d", name: "Dana", color: 4, state: "here" as const, flow: "delta.psf" },
  { actor: "actor-e", name: "Em", color: 5, state: "here" as const, flow: "epsilon.psf" },
  { actor: "actor-f", name: "Fran", color: 6, state: "here" as const, flow: "zeta.psf" },
];
const sharedHub = {
  entries: localPeople.map(({ actor, name, color, state, flow }) => {
    const place = state === "lost" ? "Disconnected · In the hub" : (flow ?? "In the hub");
    const disc = {
      id: actor,
      name,
      color,
      state,
      others: localPeople.map((person) => person.name),
      label: name + " · " + place,
    };
    return { path: flow, place, disc };
  }),
} as never;

function Fixture() {
  const shared = document.documentElement.dataset.mode === "shared";
  const [opened, setOpened] = useState<string[]>([]);
  const [notices, setNotices] = useState<unknown[]>([]);
  const [failures, setFailures] = useState<string[]>([]);
  const nextNotice = useRef(0);
  const notes = {
    show: (notice: Record<string, unknown>) => {
      const id = typeof notice.id === "string" ? notice.id : "notice-" + ++nextNotice.current;
      const item = { ...notice, id };
      setNotices((old) => [...old.filter((current) => (current as { id?: string }).id !== id), item]);
      return id;
    },
  };
  const failed = (id: string, error: unknown) => setFailures((old) => [...old, id + ": " + String(error)]);
  const offerState = useExampleOffer("examples", notes as never, failed as never);
  const open = (path: string) => setOpened((old) => [...old, path]);

  return (
    <main>
      {shared ? <HubPeople hub={sharedHub} open={open} /> : <People people={localPeople} open={open} />}
      <button type="button" onClick={() => void offerState.openAnExample("Examples/demo")}>
        Offer example
      </button>
      {offerState.offer && (
        <ExampleOffer
          key={offerState.offerKey(offerState.offer)}
          name={offerState.offer.name}
          pkg={offerState.offer.pkg}
          version={offerState.offer.version}
          adds={offerState.offer.adds}
          adapter={offerState.exampleOfferAdapter(offerState.offer)}
          onClose={offerState.closeOffer}
        />
      )}
      <output data-testid="opened">{opened.join("|")}</output>
      <output data-testid="notices">{JSON.stringify(notices)}</output>
      <output data-testid="failures">{failures.join("|")}</output>
    </main>
  );
}

createRoot(document.getElementById("root")!).render(<Fixture />);
