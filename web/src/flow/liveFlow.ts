import { DocumentSession, type Ask } from "@paperboatlab/collab/session";
import { commandKey, dialogOpen } from "@paperboatlab/ui";
import { useLayoutEffect, useRef, useState } from "react";
import { askLive, stem, type OpenedFile } from "../hubs.ts";
import type { Notice } from "../projectSession.ts";
import type { BlockDef, Connectors, Graph, StationFlow } from "../protocol.ts";
import { fromGraph, toFlow } from "./flowGraph.ts";
import { type FlowNode, type Wire, withoutLooseWires, wireEnd } from "./flowModel.ts";
import { applyEdit, canonical, type Edit, flowAdapter, FlowHistory, same, topology } from "./liveGraph.ts";
import { collapseLinks } from "./pssLinks.ts";
import { wireRules } from "./wireRules.ts";

type View = { nodes: FlowNode[]; edges: Wire[] };
type Options = View & {
  file: OpenedFile | null;
  original: StationFlow | null;
  root?: string;
  blocks: BlockDef[];
  connectors?: Connectors;
  locked: boolean;
  settings: unknown;
  setNodes: (nodes: FlowNode[]) => void;
  setEdges: (edges: Wire[]) => void;
};
type Draft = { base: Graph; document: StationFlow };
const asGraph = (view: View) => toFlow(view.nodes, withoutLooseWires(view.nodes, view.edges));
const selected = <T extends { id: string; selected?: boolean }>(items: T[], old: T[]) => {
  const keys = new Set(old.filter((n) => n.selected).map((n) => n.id));
  return items.map((n) => (keys.has(n.id) ? { ...n, selected: true } : n));
};

class GraphSession extends DocumentSession<Graph, Edit> {
  readonly history = new FlowHistory();

  // DocumentSession validates the interval and acknowledges our own
  // prefix before receive. Keep every accepted peer transition, including
  // changes that cancel out before the next paint.
  protected override receive(steps: unknown[]) {
    const received = super.receive(steps);
    if (!received) return null;
    let graph = this.state;
    for (const step of steps as Edit[]) {
      // The server's graphs omit local edits still waiting to be sent.
      graph = this.live.unconfirmed.length ? applyEdit(step, graph) : step.after;
      this.history.peer(graph);
    }
    return received;
  }

  get confirmedGraph() {
    return this.live.base;
  }
}

// SessionStorage is a recovery copy for this tab only. Neither delivery
// nor discovery ever reads another window's storage.
function start(o: Options, original: StationFlow, key: string, render: () => void) {
  const { hub, path } = o.file!;
  const initial = asGraph(o);
  const { flow: _flow, ...header } = original;
  const windowId = crypto.randomUUID();
  const settings = canonical(o.settings);
  let view: View = o;
  let previous = collapseLinks(initial);
  let alive = true,
    joined = "",
    failure = "",
    why = "",
    peers = 0,
    requests = 0;
  let pending = false;
  const controller = new AbortController();
  // A drag is one local edit. A reply already in flight must not paint
  // over the gesture before its final position enters the pending queue.
  const afterDrag: (() => void)[] = [];
  const dragging = () => view.nodes.some((n) => n.dragging);
  const resume = () => {
    for (const done of afterDrag.splice(0)) done();
  };
  const expanded = (g: Graph) => fromGraph(applyEdit({ before: original.flow, after: g }, initial, false), o.blocks);
  const check = (g: Graph) => {
    topology(g);
    const { nodes, edges } = expanded(g);
    const connectors = o.connectors ?? {};
    const rules = wireRules(nodes, connectors);
    const taken = new Set<string>();
    for (const w of edges) {
      const connection = {
        source: w.source,
        sourceHandle: w.sourceHandle ?? null,
        target: w.target,
        targetHandle: w.targetHandle ?? null,
      };
      const problem = rules.refusal(connection);
      if (problem) throw new Error(problem);
      if (wireEnd(rules.defOf(w.source), w.sourceHandle, "outputs", connectors)?.kind === "acausal") continue;
      const slot = JSON.stringify(
        rules.wireType(w) === "step" ? [w.source, w.sourceHandle, "out"] : [w.target, w.targetHandle, "in"],
      );
      if (taken.has(slot)) throw new Error("Another wire already uses this port.");
      taken.add(slot);
    }
  };

  function stop() {
    alive = false;
    controller.abort();
    resume();
    window.clearInterval(timer);
    void session.close(true);
  }
  function reject(e: unknown) {
    if (!alive) return;
    failure = e instanceof Error ? e.message : String(e);
    stop();
    render();
  }

  const ask: Ask = async (route, body, keepalive) => {
    if (route === "keep" || (!alive && route !== "leave")) {
      reject("The file changed while your edits were waiting.");
      return { status: 412, body: null };
    }
    requests++;
    try {
      const answer = await askLive(
        hub!,
        path,
        { ...body, route, ...(joined ? { session: joined } : { header }) },
        keepalive,
        route === "leave" ? undefined : controller.signal,
      );
      if (alive && dragging() && (route === "join" || route === "steps"))
        await new Promise<void>((done) => afterDrag.push(done));
      const b = answer.body;
      if (!alive) return { status: 412, body: null };
      if (answer.status === 200) {
        if (route === "steps") why = "";
        if (route === "here" && peers !== b.windows - 1) {
          peers = b.windows - 1;
          render();
        }
        if (route === "join") {
          joined = b.session;
          peers = b.windows - 1;
          const graph = JSON.parse(b.text) as Graph;
          try {
            check(graph);
          } catch (e) {
            reject(e);
            throw e;
          }
          b.text = canonical(graph);
          if (!same(graph.groups, original.flow.groups) || graph.flow !== original.flow.flow)
            reject("The file changed. Open it again.");
          render();
        }
        if (route === "steps" && typeof b.version === "number") {
          // The server returns success only after the rename and flush.
          session.event({ type: "live-saved", path, session: joined, epoch: 1, version: b.version });
        }
      } else if (answer.status === 409 && b?.steps) {
        session.event({ type: "live-saved", path, session: joined, epoch: 1, version: b.version });
      } else if (answer.status === 409 && b?.resync) {
        if (session.pending) reject("Other changes overtook this draft. Save a copy.");
        history.past = [];
        history.future = [];
      } else if ([400, 404, 412, 422].includes(answer.status)) {
        reject("The file changed or is no longer available. Open it again.");
      } else if (answer.status !== 409) {
        why = b?.why || "Couldn't write this flow.";
        render();
      }
      return answer;
    } catch (e) {
      if (e instanceof SyntaxError) reject(e);
      throw e;
    } finally {
      requests--;
    }
  };
  const session = new GraphSession(
    {
      path,
      text: canonical(original.flow),
      window: windowId,
      ask,
      connected: () => alive,
      later: (fn, ms) =>
        window.setTimeout(() => {
          if (alive) fn();
        }, ms),
    },
    flowAdapter(check, reject),
  );
  const { history } = session;

  function paint(g: Graph) {
    if (!alive) return;
    const next = expanded(g);
    previous = collapseLinks(asGraph(next));
    o.setNodes(selected(next.nodes, view.nodes));
    o.setEdges(selected(next.edges, view.edges));
    render();
  }
  function keep(after: Graph) {
    const draft: Draft = { base: session.confirmedGraph, document: { ...original, flow: after } };
    sessionStorage.setItem(key, JSON.stringify(draft));
    pending = true;
  }
  function send(edit: Edit) {
    keep(edit.after);
    session.edit(edit);
    render();
  }
  session.watch((g) => {
    if (!alive) return;
    try {
      if (session.pending) keep(session.state);
      paint(JSON.parse(g));
    } catch (e) {
      reject(e);
    }
  });
  session.subscribe((s) => {
    if (!alive) return;
    if (s.off || s.gone) return reject("Couldn't join this flow. Open it again.");
    if (!session.pending && s.head === "saved" && pending) {
      sessionStorage.removeItem(key);
      pending = false;
    }
    render();
  });
  // Poll the cursor only. DocumentSession rejoins for changed versions,
  // reconciles missing batches and handles its own outstanding receipt.
  const timer = window.setInterval(async () => {
    if (requests || dragging()) return;
    if (!joined || session.status().away) return session.again();
    try {
      const answer = await ask("here", { window: windowId });
      if (answer.status !== 200 || answer.body?.version !== session.version) session.again();
    } catch {
      session.away();
    }
  }, 650);

  try {
    check(original.flow);
    const stored = sessionStorage.getItem(key);
    if (stored) {
      const draft = JSON.parse(stored) as Draft;
      pending = true;
      if (!same(draft.document.flow, original.flow)) {
        if (!same(draft.base, original.flow) || !same({ ...draft.document, flow: null }, { ...original, flow: null }))
          throw new Error("The file changed since this draft. Download the draft to keep both.");
        send({ before: draft.base, after: draft.document.flow });
        paint(session.state);
      }
    }
    session.start();
  } catch (e) {
    reject(e);
  }

  return {
    file: o.file,
    settings,
    history,
    stop,
    copy(doc: StationFlow) {
      // Save as takes this window's settings and its current canvas, plus
      // any extensions that aren't part of the editable fields.
      const {
        station: _station,
        variables: _variables,
        overrides: _overrides,
        run: _run,
        board: _board,
        ...extra
      } = original;
      return { ...extra, ...doc, flow: failure ? collapseLinks(doc.flow) : session.state };
    },
    get dirty() {
      return pending || !!failure;
    },
    get lock() {
      return failure || (!session.status().joined ? "Joining the live flow" : "");
    },
    get label() {
      if (failure) return "Live conflict";
      if (why || session.status().away) return pending ? "Not saved · retrying" : "Reconnecting";
      if (!session.status().joined) return "Joining…";
      return `Live · ${peers + 1} · ${pending ? "saving" : "saved"}`;
    },
    get detail() {
      return failure || why || "Live windows including this one. Only the Flow canvas saves live.";
    },
    discard: () => {
      stop();
      sessionStorage.removeItem(key);
    },
    update(next: View) {
      view = next;
      if (!alive || dragging()) return;
      resume();
      const current = collapseLinks(asGraph(next));
      if (same(previous, current)) return;
      try {
        const before = session.state;
        const after = applyEdit({ before: previous, after: current }, before, false);
        previous = current;
        if (same(before, after)) return;
        history.add({ before, after });
        send({ before, after });
      } catch (e) {
        // A gesture outside the pilot (such as grouping) can fail
        // before there is an encodable step. Keep that canvas too.
        if (!same(previous, current)) {
          try {
            keep(current);
          } catch (storageError) {
            return reject(storageError);
          }
        }
        reject(e);
      }
    },
    step(redo: boolean) {
      if (!alive) return;
      try {
        const edit = history.step(session.state, redo, check);
        if (!edit) return;
        send(edit);
        paint(edit.after);
      } catch (e) {
        reject(e);
      }
    },
    async save() {
      if (!alive || !(await session.save()).saved || session.pending || !alive)
        throw new Error(failure || why || "The live flow hasn't been saved yet.");
    },
  };
}

function storedDraft(key: string): Draft | null {
  try {
    return JSON.parse(sessionStorage.getItem(key) ?? "null") as Draft | null;
  } catch {
    return null;
  }
}

export function useLiveFlow(o: Options) {
  const [, refresh] = useState(0);
  const current = useRef<ReturnType<typeof start> | null>(null);
  const live = current.current?.file === o.file ? current.current : null;
  const key = canonical(["live-flow", o.root, o.file?.hub, o.file?.path]);
  const otherChanges = live && live.settings !== canonical(o.settings);
  useLayoutEffect(
    () => () => {
      current.current?.stop();
      current.current = null;
    },
    [o.file],
  );
  useLayoutEffect(() => {
    live?.update(o);
  }, [live, o.nodes, o.edges]);
  // The kit stops a window when a different server answers. Its Reload
  // must open the right hub and file before offering this tab's draft.
  useLayoutEffect(() => {
    if (!live || !o.file?.hub) return;
    const url = new URL(location.href);
    const open = `${o.file.hub}:${o.file.path}`;
    url.searchParams.set("open", open);
    window.history.replaceState(window.history.state, "", url);
    const leaving = (event: PageTransitionEvent) => {
      if (!event.persisted) live.stop();
    };
    window.addEventListener("pagehide", leaving);
    return () => {
      window.removeEventListener("pagehide", leaving);
      const now = new URL(location.href);
      if (now.searchParams.get("open") === open) {
        now.searchParams.delete("open");
        window.history.replaceState(window.history.state, "", now);
      }
    };
  }, [live, o.file]);
  const step = (redo: boolean) => {
    if (!o.locked) live?.step(redo);
  };
  useLayoutEffect(() => {
    if (!live) return;
    function keys(e: KeyboardEvent) {
      if (
        o.locked ||
        !commandKey(e) ||
        dialogOpen() ||
        (e.target as HTMLElement)?.closest?.("input,textarea,select,[contenteditable=true]")
      )
        return;
      const k = e.key.toLowerCase();
      if (k !== "z" && k !== "y") return;
      e.preventDefault();
      step(k === "y" || e.shiftKey);
    }
    window.addEventListener("keydown", keys);
    return () => window.removeEventListener("keydown", keys);
  }, [live, o.locked]);

  return {
    live,
    dirty: live?.dirty || !!otherChanges,
    control(project: { canJoin: () => boolean; tell: (notice: Notice) => void }) {
      const close = { label: "Close" };
      if (live)
        return {
          label: live.label,
          title: live.detail,
          click: () => {
            const actions: Notice["actions"] = [];
            const draft = storedDraft(key);
            if (draft)
              actions.push({
                label: "Download draft",
                run: () => {
                  const a = document.createElement("a");
                  a.href = URL.createObjectURL(
                    new Blob([JSON.stringify(draft.document, null, 2)], { type: "application/json" }),
                  );
                  a.download = `${stem(o.file?.path ?? "flow")}-draft.psf`;
                  a.click();
                  window.setTimeout(() => URL.revokeObjectURL(a.href), 1000);
                },
              });
            project.tell({
              title: live.label,
              text: [live.detail, "Use Save as to keep other changes in a separate file."],
              actions: [...actions, close],
            });
          },
        };
      return {
        label: storedDraft(key) ? "Recover live draft" : "Edit live",
        title: "Share Flow canvas edits with other windows. Changes save automatically.",
        click: () => {
          if (o.locked || !project.canJoin())
            return project.tell({
              title: "Edit live",
              text: ["Save this flow and stop any run before joining."],
              actions: [close],
            });
          if (o.original && o.file?.hub && !current.current) {
            current.current = start(o, o.original, key, () => refresh((n) => n + 1));
            refresh((n) => n + 1);
          }
        },
      };
    },
    async save() {
      if (otherChanges) throw new Error("Use Save as to keep changes outside the Flow canvas.");
      await live?.save();
    },
    history: {
      canUndo: !!live?.history.past.length,
      canRedo: !!live?.history.future.length,
      undo: () => step(false),
      redo: () => step(true),
    },
  };
}
