// Simplicial keeps install jobs, notifications and scoped example opening; the kit owns offer sequencing and retry UI.
import {
  type Example,
  type ExampleOfferAdapter,
  installOffer,
  offeredAddons,
  type OfferedAddon,
  type useToasts,
} from "@paperboatlab/ui";
import { useRef, useState } from "react";
import { failed as failure, toast } from "./docs.ts";
import { installPackage, listExamples, openExample, packagePlan } from "./hubs.ts";
import type { MessageId, Values } from "./messages.ts";

/** An example offered with the package to install for it, and what the package adds (once its dry run says). */
export type Offer = {
  id: string;
  name: string;
  pkg: string;
  version?: string;
  index?: string;
  adds?: OfferedAddon[];
};

/** from: the folder an example opens beside; notes: the window toasts; failed: say an error there. */
export function useExampleOffer(
  from: string | undefined,
  notes: ReturnType<typeof useToasts>,
  failed: (id: MessageId, err: unknown, params?: Values) => void,
) {
  const [examples, setExamples] = useState<Example[]>([]);
  const [offer, setOffer] = useState<Offer | null>(null);
  const offerSequence = useRef(0);
  const [currentOfferKey, setCurrentOfferKey] = useState(0);
  const offerExample = (o: Offer) => {
    setCurrentOfferKey(++offerSequence.current);
    setOffer(o);
    const said = (adds: OfferedAddon[]) =>
      setOffer((x) => (x && x.id === o.id && x.pkg === o.pkg ? { ...x, adds } : x));
    packagePlan(o.pkg).then(
      (plan) => said(offeredAddons(plan)),
      () => said([]),
    );
  };
  const openAnExample = (id: string) =>
    openExample(id, from).catch((e) => {
      const i = installOffer(e);
      if (!i) return failed("simplicial.msg.example-not-opened", e);
      offerExample({
        id,
        name: examples.find((x) => x.id === id)?.name ?? id.split("/").pop()!,
        pkg: i.package,
        version: i.version || undefined,
      });
    });
  const install = async (o: Offer) => {
    const t = notes.show({
      ...toast("simplicial.msg.package-installing", { package: o.pkg, line: "for the example " + o.name }),
      state: "working",
    });
    const version = o.version ?? examples.find((x) => x.id === o.id)?.version ?? "";
    try {
      await installPackage(o.pkg, version, (line) =>
        notes.show({
          id: t,
          ...toast("simplicial.msg.package-installing", { package: o.pkg, line }),
          state: "working",
        }),
      );
      setExamples(await listExamples());
      notes.show({
        id: t,
        ...toast("simplicial.msg.package-installed", {
          package: o.pkg,
          version: version ? " " + version : "",
          example: o.name,
        }),
      });
    } catch (e) {
      notes.show({ id: t, ...failure("simplicial.msg.package-not-installed", e, { package: o.pkg }) });
      throw e;
    }
  };
  const openOffered = async (o: Offer) => {
    try {
      await openExample(o.id, from);
    } catch (e) {
      const i = installOffer(e);
      if (i) {
        offerExample({
          id: o.id,
          name: examples.find((x) => x.id === o.id)?.name ?? o.name,
          pkg: i.package,
          version: i.version || undefined,
        });
      } else {
        failed("simplicial.msg.example-not-opened", e);
      }
      throw e;
    }
  };
  const exampleOfferAdapter = (o: Offer): ExampleOfferAdapter => ({
    install: () => install(o),
    open: () => openOffered(o),
    error: (cause) => (cause instanceof Error ? cause.message : String(cause)),
  });
  return {
    examples,
    /** Read the examples again. */
    loadExamples: () => void listExamples().then(setExamples),
    offer,
    offerKey: (o: Offer) => currentOfferKey + ":" + o.id + ":" + o.pkg,
    closeOffer: () => setOffer(null),
    offerExample,
    openAnExample,
    exampleOfferAdapter,
  };
}
