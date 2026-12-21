import { DocumentSession, type Ask, type LiveOptions } from "@paperboatlab/collab/session";
import { useLayoutEffect, useRef, useState } from "react";
import { askLive, GUEST, stem, type OpenedFile } from "../hubs.ts";
import { WINDOW_ID } from "../presence.ts";
import { readLayout } from "../board/boardLayout.ts";
import { applyOverrides, diff } from "../project.ts";
import type { Notice } from "../projectSession.ts";
import type { BlockDef, Connectors, Graph, StationFlow, StationRef, Variables } from "../protocol.ts";
import { fromGraph, toFlow } from "./flowGraph.ts";
import { type FlowNode, type Wire, withoutLooseWires, wireEnd } from "./flowModel.ts";
import {
  applyEdit,
  expandGraph,
  canonical,
  type Edit,
  flowAdapter,
  FlowHistory,
  type LiveDocument,
  recoveryEdits,
  same,
  topology,
} from "./liveGraph.ts";
import { collapseLinks } from "./pssLinks.ts";
import { wireRules } from "./wireRules.ts";

type View = { board?: StationFlow["board"]; nodes: FlowNode[]; edges: Wire[]; variables: Variables };
type Options = View & {
  file: OpenedFile | null;
  original: StationFlow | null;
  root?: string;
  blocks: BlockDef[];
  connectors?: Connectors;
  locked: boolean;
  settings: unknown;
  setBoard: (layout: StationFlow["board"]) => void;
  scratchpad: boolean;
  starter: Variables;
  setVariables: (variables: Variables) => void;
  setNodes: (nodes: FlowNode[]) => void;
  setEdges: (edges: Wire[]) => void;
};
type Draft = { base: LiveDocument | Graph; document: StationFlow };
const changedDraft = "The file changed since this draft. Download the draft to keep both.";
const asGraph = (view: Pick<View, "nodes" | "edges">) => toFlow(view.nodes, withoutLooseWires(view.nodes, view.edges));

function shared({ flow, variables, overrides, board }: StationFlow): LiveDocument {
  return { flow, variables, board, variableOverrides: overrides?.variables };
}

function header({ board: _board, flow: _flow, variables: _variables, overrides, ...rest }: StationFlow) {
  const { variables: _vars, ...other } = overrides ?? {};
  return Object.keys(other).length ? { ...rest, overrides: other } : rest;
}

function documentOf(original: StationFlow, { flow, variables, board, variableOverrides }: LiveDocument): StationFlow {
  const result = { ...original, flow, variables, board };
  if (!same(original.overrides?.variables, variableOverrides)) {
    result.overrides = { ...original.overrides, variables: variableOverrides };
    if (!variableOverrides && !Object.keys(result.overrides).some((k) => k !== "variables")) delete result.overrides;
  }
  return result;
}
const selected = <T extends { id: string; selected?: boolean }>(items: T[], old: T[]) => {
  const keys = new Set(old.filter((n) => n.selected).map((n) => n.id));
  return items.map((n) => (keys.has(n.id) ? { ...n, selected: true } : n));
};

class GraphSession extends DocumentSession<LiveDocument, Edit> {
  readonly history: FlowHistory;
  recovery?: LiveDocument;
  private readonly reject: (error: unknown) => void;
  private readonly linked?: Graph;

  constructor(options: LiveOptions, check: (g: Graph) => void, reject: (error: unknown) => void, linked?: Graph) {
    super(options, flowAdapter(check, reject, linked));
    this.linked = linked;
    this.history = new FlowHistory(check, linked);
    this.reject = reject;
  }

  // DocumentSession validates the interval and acknowledges our own
  // prefix before receive. Keep every accepted peer transition, including
  // changes that cancel out before the next paint.
  protected override receive(steps: unknown[]) {
    // A changed base cannot silently transform a draft being recovered.
    // A lost write reply can also arrive as our prefix of this interval.
    if (this.recovery) {
      if (this.hasUnconfirmedEdits || !same(this.live.base, this.recovery)) {
        this.reject(changedDraft);
        return null;
      }
      this.recovery = undefined;
    }
    const received = super.receive(steps);
    if (!received) return null;
    let graph = this.state;
    for (const step of steps as Edit[]) {
      // The server's graphs omit local edits still waiting to be sent.
      graph = this.hasUnconfirmedEdits ? applyEdit(step, graph, true, this.linked) : step.after;
      this.history.peer(graph);
    }
    return received;
  }

  get confirmedDocument() {
    return this.live.base;
  }

  get hasUnconfirmedEdits() {
    return this.live.unconfirmed.length > 0;
  }
}

// SessionStorage is a recovery copy for this tab only. Neither delivery
// nor discovery ever reads another window's storage.
function start(o: Options, original: StationFlow, key: string, render: () => void) {
  const { hub, path } = o.file!;
  const initial = asGraph(o);
  let baseline = original;
  const opened = shared(baseline);
  const windowId = WINDOW_ID;
  const settings = canonical(o.settings);
  let view: View = o;
  const starter = { station: null, variables: o.starter };
  const asView = (flow: Graph, variables: Variables, board: View["board"]): LiveDocument => {
    const { own, overrides } = diff(starter, { station: null, variables });
    return { board, flow: collapseLinks(flow), variables: own, variableOverrides: overrides.variables };
  };
  let previous = asView(initial, o.variables, o.board);
  let alive = true,
    joined = "",
    failure = "",
    why = "",
    windows = 0,
    closing = false,
    requests = 0;
  let pending = false;
  let stationOnSave: StationRef | undefined;
  const controller = new AbortController();
  // A drag is one local edit. A reply already in flight must not paint
  // over the gesture before its final position enters the pending queue.
  const afterDrag: (() => void)[] = [];
  const dragging = () => view.nodes.some((n) => n.dragging);
  const resume = () => {
    for (const done of afterDrag.splice(0)) done();
  };
  const expanded = (g: Graph) => fromGraph(expandGraph(baseline.flow, g, initial), o.blocks);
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

  function stop(isClosing = false) {
    closing = closing || isClosing;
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
        {
          ...body,
          route,
          ...(route === "save" && stationOnSave ? { station: stationOnSave } : {}),
          ...(route === "save" && o.scratchpad ? { scratchpad: true } : {}),
          ...(route === "leave" && closing ? { closing: true } : {}),
          ...(joined ? { session: joined } : { header: header(baseline), expected: session.recovery && opened }),
        },
        keepalive,
        route === "leave" ? undefined : controller.signal,
      );
      if (alive && dragging() && (route === "join" || route === "steps"))
        await new Promise<void>((done) => afterDrag.push(done));
      const b = answer.body;
      if (!alive) return { status: 412, body: null };
      if (answer.status === 200) {
        if (route === "steps") why = "";
        if ((route === "here" || route === "join") && windows !== b.windows) {
          windows = b.windows;
          if (route === "here") render();
        }
        if (route === "join") {
          joined = b.session;
          const state = JSON.parse(b.text) as LiveDocument;
          const graph = state.flow;
          try {
            check(graph);
          } catch (e) {
            reject(e);
            throw e;
          }
          b.text = canonical(state);
          render();
        }
        if (route === "steps" && typeof b.version === "number") {
          // The server returns success only after the rename and flush.
          session.event({ type: "live-saved", path, session: joined, epoch: 1, version: b.version });
        }
      } else if (answer.status === 409 && b?.steps) {
        why = "";
        session.event({ type: "live-saved", path, session: joined, epoch: 1, version: b.version });
      } else if (answer.status === 409 && b?.resync) {
        if (session.pending) reject("Other changes overtook this draft. Save a copy.");
        history.past = [];
        history.future = [];
      } else if ([400, 404, 412, 422].includes(answer.status)) {
        reject(
          session.recovery ? changedDraft : b?.why || "The file changed or is no longer available. Open it again.",
        );
      } else if (answer.status !== 409) {
        if (route === "steps" && session.hasUnconfirmedEdits) session.recovery ??= session.state;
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
      text: canonical(opened),
      window: windowId,
      ask,
      connected: () => alive,
      later: (fn, ms) =>
        window.setTimeout(() => {
          if (alive) fn();
        }, ms),
    },
    check,
    reject,
    initial,
  );
  const { history } = session;

  function paint(g: LiveDocument) {
    if (!alive) return;
    if (g.board !== undefined && !readLayout(g.board)) throw Error("Invalid Board layout. Reopen this flow.");
    const next = expanded(g.flow);
    const station = applyOverrides(starter, { variables: g.variableOverrides }, null, "");
    const variables = [...station.variables, ...(g.variables ?? [])];
    previous = asView(asGraph(next), variables, g.board);
    if (!same(g.board, view.board)) o.setBoard(g.board);
    if (!same(variables, view.variables)) o.setVariables(variables);
    o.setNodes(selected(next.nodes, view.nodes));
    o.setEdges(selected(next.edges, view.edges));
    render();
  }
  function keep(after: LiveDocument) {
    if (session.recovery) return;
    const draft: Draft = { base: session.confirmedDocument, document: documentOf(baseline, after) };
    sessionStorage.setItem(key, JSON.stringify(draft));
    pending = true;
  }
  function send(edit: Edit) {
    keep(edit.after);
    session.edit(edit);
    render();
  }
  session.watch(() => {
    if (!alive) return;
    try {
      if (session.recovery && !same(session.state, session.recovery)) return reject(changedDraft);
      // pending also counts stranded edits awaiting keep. In that case the
      // watched state is the replacement, not the draft from this window.
      if (session.hasUnconfirmedEdits) keep(session.state);
      paint(session.state);
    } catch (e) {
      reject(e);
    }
  });
  session.subscribe((s) => {
    if (!alive) return;
    if (s.off || s.gone) return reject("Couldn't join this flow. Open it again.");
    if (!session.pending && s.head === "saved" && pending) {
      if (session.recovery && !same(session.confirmedDocument, session.recovery)) return reject(changedDraft);
      sessionStorage.removeItem(key);
      session.recovery = undefined;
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
    check(baseline.flow);
    const stored = sessionStorage.getItem(key);
    if (stored) {
      const draft = JSON.parse(stored) as Draft;
      pending = true;
      const target = shared(draft.document);
      session.recovery = target;
      paint(target);
      // Earlier tabs kept just the graph as the base, with fixed variables.
      const base = "nodes" in draft.base ? { ...target, flow: draft.base } : draft.base;
      if (!same(header(draft.document), header(baseline)) || (!same(target, opened) && !same(base, opened)))
        throw new Error(changedDraft);
      if (!same(target, opened)) {
        for (const edit of recoveryEdits(opened, target, initial)) session.edit(edit);
      }
    }
    session.start();
  } catch (e) {
    reject(e);
  }

  return {
    file: o.file,
    get room() {
      return GUEST && alive && joined && hub && session.status().joined && !session.status().away ? joined : undefined;
    },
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
      } = baseline;
      return { ...extra, ...doc, flow: failure ? collapseLinks(doc.flow) : session.state.flow };
    },
    get dirty() {
      return pending || !!failure;
    },
    get lock() {
      return (
        failure ||
        (session.recovery ? "Recovering the live draft" : !session.status().joined ? "Joining the live flow" : "")
      );
    },
    get label() {
      if (failure) return "Live conflict";
      if (why || session.status().away) return pending ? "Not saved · retrying" : "Reconnecting";
      if (!session.status().joined) return "Joining…";
      return pending ? "Live · saving" : "Live · saved";
    },
    get detail() {
      return (
        failure ||
        why ||
        `The Flow canvas, variables and Board save live. ${windows} connected window${windows === 1 ? "" : "s"}.`
      );
    },
    discard: () => {
      stop();
      sessionStorage.removeItem(key);
    },
    update(next: View) {
      view = next;
      if (!alive || session.recovery || dragging()) return;
      resume();
      const current = asView(asGraph(next), next.variables, next.board);
      if (same(previous, current)) return;
      try {
        const before = session.state;
        const after = applyEdit({ before: previous, after: current }, before, false, initial);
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
      if (!alive || session.recovery) return;
      try {
        const edit = history.step(session.state, redo);
        if (!edit) return render();
        send(edit);
        paint(edit.after);
      } catch (e) {
        reject(e);
      }
    },
    async save(station?: StationRef) {
      stationOnSave = station;
      try {
        if (!alive || !(await session.save()).saved || session.pending || pending || !alive)
          throw new Error(failure || why || "The live flow hasn't been saved yet.");
        if (station) baseline = { ...baseline, station };
      } finally {
        stationOnSave = undefined;
      }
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
  }, [live, o.nodes, o.edges, o.variables, o.board]);
  // The kit stops a window when a different server answers. Its Reload
  // must open the right hub and file before offering this tab's draft.
  useLayoutEffect(() => {
    if (!live || !o.file?.hub) return;
    const url = new URL(location.href);
    const open = `${o.file.hub}:${o.file.path}`;
    url.searchParams.set("open", open);
    window.history.replaceState(window.history.state, "", url);
    const leaving = (event: PageTransitionEvent) => {
      if (!event.persisted) live.stop(true);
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
  function join() {
    if (o.original && o.file?.hub && !current.current) {
      current.current = start(o, o.original, key, () => refresh((n) => n + 1));
      refresh((n) => n + 1);
    }
  }
  const step = (redo: boolean) => {
    if (!o.locked) live?.step(redo);
  };

  return {
    live,
    join,
    dirty: live?.dirty || !!otherChanges,
    control(project: { canJoin: () => boolean; tell: (notice: Notice) => void }, automatic = false) {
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
      if (automatic)
        return {
          label: "Joining…",
          title: "Waiting for the shared flow to finish opening",
          click: () =>
            project.tell({
              title: "Joining the flow",
              text: ["The saved flow connects automatically. Save a copy first if you have local changes."],
              actions: [close],
            }),
        };
      return {
        label: storedDraft(key) ? "Recover live draft" : "Edit live",
        title: "Share the Flow canvas and variables with other windows. Changes save automatically.",
        click: () => {
          if (o.locked || !project.canJoin())
            return project.tell({
              title: "Edit live",
              text: ["Save this flow and stop any run before joining."],
              actions: [close],
            });
          join();
        },
      };
    },
    async save(station?: StationRef) {
      if (otherChanges) throw new Error("Use Save as to keep changes outside the Flow canvas and variables.");
      await live?.save(station);
    },
    history: {
      canUndo: !!live?.history.past.length,
      canRedo: !!live?.history.future.length,
      undo: () => step(false),
      redo: () => step(true),
    },
  };
}
