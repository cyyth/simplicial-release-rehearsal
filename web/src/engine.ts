import type { Entity as StageEntity } from "@paperboatlab/ui/stage";
import { heardServer, serverFetch, serverReplaced } from "@paperboatlab/ui/workspace";
import { useCallback, useEffect, useReducer, useRef } from "react";
import { PAGE_SERVER, GUEST } from "./hubs.ts";
import { TraceStore } from "./traces.ts";
import { ReplayStore, runSpan, type Playback, type ReplayRecord, type ReplayState } from "./replay.ts";
import type {
  AnalysisDef,
  BlockDef,
  ClientMsg,
  Connectors,
  BoardLayout,
  Entity,
  FlowType,
  Graph,
  MonitorState,
  ObjectDef,
  RunSettings,
  RunStatus,
  ServerMsg,
  Station,
  StationFlow,
  StationFlow0,
  StationView,
  ToolkitStatus,
  Variables,
  VectorComponent,
  View,
} from "./protocol.ts";

/** The run the station is on, or last ran. */
export type RunState = {
  id: string;
  progress: number;
  status: "running" | RunStatus;
  waiting?: boolean;
  startedAt?: number;
  simTime?: number;
  /** The speed the run took during it (run.speed, #219); absent: the one it started with. */
  speed?: number;
  /** Where the run was (wall clock, ms, and its own clock) when it took that speed: pacing goes on from there. */
  pacedFrom?: { at: number; simTime?: number; progress: number };
  /** How its solver took part (run.finished.integrated): Run settings says what changes nothing. */
  integrated?: "none" | "clock" | "solver";
  /** Why it failed, as its host said (run.finished.error: a station module that ran out of memory in Paperboat's
   *  station host). The run notch says it before anything else. */
  error?: string;
  /** The last error it logged that names no block (a setting the station refused): the run notch says it when no
   *  block failed the run. */
  logged?: string;
  /** Where the engine kept its results, every sample (run.finished.results): Save results… writes them from there. */
  results?: Extract<ServerMsg, { type: "run.finished" }>["results"];
};

/** Each block's resolved sample time in the last run (run.sample_times, #126), by node id. */
export type SampleTimes = Extract<ServerMsg, { type: "run.sample_times" }>["nodes"];

/** What a package change made anywhere did to the toolkits (toolkits.status' `changed`). */
export type ToolkitChanged = NonNullable<Extract<ServerMsg, { type: "toolkits.status" }>["changed"]>;

export type EngineState = {
  connection: "connecting" | "open" | "closed";
  engine: string;
  /** The Paperboat build serving the station (hello.version); absent: an older station. */
  version?: string;
  /** Why this C++ station runs natively, not from its module (hello.native, paperboat#392): the run notch says it. */
  native?: string;
  /** How the Station page shows the station (from hello). */
  stationView: StationView;
  /** The station's run defaults (from hello); empty if it didn't say. */
  runDefaults: RunSettings;
  /** Available optional toolkits and their installation status (from hello and toolkits.status). */
  toolkits: ToolkitStatus[];
  /** The last toolkit change made anywhere (paperboat#258; toolkits.status' `changed`): a new object for each. */
  toolkitChange?: ToolkitChanged;
  /** The flow types a sheet may be (from hello, #9); absent: an older station that doesn't say. */
  flows?: FlowType[];
  /** The station hears the folder the page has open (hello.workspace: the scratchpad's, simplicial#412). */
  workspace?: boolean;
  blocks: BlockDef[];
  /** The catalog's connector classes, for blocks' icon ports (§4). */
  connectors: Connectors;
  objects: ObjectDef[];
  /** The station's default Board layout (from catalog), if it shipped one. */
  board?: BoardLayout;
  /** What the imported toolkits can analyse outside the flows (catalog, pb#370). */
  analyses: AnalysisDef[];
  entities: Record<string, Entity>;
  view: View;
  /** Last graph the station asked the UI to load, or the flow file opened. */
  loaded: Graph | null;
  /** The flow file the station was started with (--psf, psf.load), for the page to open on its starter (App's load, #261). */
  served?: { name?: string; psf: StationFlow | StationFlow0 };
  /** Counts the flow files opened (File › Open): the canvas takes an opened file's flow over the user's edits. */
  opened: number;
  /** The Station as it is now: the station's (station.load), then the page's edits (station.set). */
  station: Station | null;
  /** The variables as they are now: the station's defaults (#36, variables.load), then the page's edits. */
  variables: Variables;
  /** What the station started with, before any edit: what New project goes back to. */
  starter: { graph: Graph | null; station: Station | null; variables: Variables };
  /** The same station come back (a restart, #298): what the page keeps over the starter the station sends again. Its
   *  flow (the canvas, with any edit since), and its own Station and variables (a flow file's overrides, an edit),
   *  which it sends back to the station (useEngine). `n` counts the returns. */
  back?: { n: number; graph?: Graph; station?: Station; variables?: Variables };
  /** Live variables from another client (variables.remote: Julix's session); never part of the flow. */
  remoteVariables: Variables;
  /** Who sent them ("julix"). */
  remoteSource: string;
  /** The same as the page's server has them (/__paperboat/variables.remote): Julix's, with no station or before it
   *  hears of one. The page hands them to its station (useEngine). */
  pageVariables: Variables;
  pageSource: string;
  /** What the variables come to (variables.values), and why not when they don't hold. */
  varValues: Record<string, number | boolean | string>;
  varError: { text: string; at?: string } | null;
  run: RunState | null;
  /** Every monitor's plotted history (traces.ts), kept outside React state. */
  traces: TraceStore;
  /** The run's Station changes over time, for replay (#284); kept outside React state too. */
  sceneHistory: ReplayStore;
  /** The playhead through the last run (#284); null: live (or nothing to replay). */
  replay: ReplayState | null;
  /** The replay speed and loop the user picked: they outlast a replay (Esc, a new run). */
  playback: Playback;
  /** Ticks when `traces` changed, at most once per animation frame: what plots re-render on. */
  traceVersion: number;
  /** The latest value each monitor sent: what a Display or Image view shows. */
  latest: Record<string, number | string | number[]>;
  /** Component labels for a vector a monitor shows (a Display's readout, a Graph's legend). */
  vectorComponents: Record<string, VectorComponent[]>;
  /** Blocks whose last `node.state` was running (where a Step flow run is). */
  active: string[];
  /** The last run's sample times (View › Sample times). */
  sampleTimes: SampleTimes;
  /** Blocks the last run named as failing it. */
  failed: string[];
  /** Blocks waiting their turn in the run (node.state queued); none once it has finished. */
  queued: string[];
  /** Blocks the last run reused from an earlier one (node.state cached). */
  cached: string[];
  /** How far each block's long step has got (node.progress), 0 to 1. */
  progress: Record<string, number>;
  /** Each block's metric series (#17): points [x, y] in arrival order, at most MAX_METRIC_POINTS. */
  metrics: Record<string, Record<string, MetricSeries>>;
  /** What each monitor says (monitor.state), by its input (`in` when it has one): what a Lamp shows. */
  monitorStates: Record<string, Record<string, MonitorReading>>;
  /** The latest live picture each block drew (frame). */
  frames: Record<string, FrameMsg>;
  /** Console lines; `node` is the block (or station object) that wrote it or failed. */
  logs: { level: string; text: string; node?: string; msg?: string }[];
};

export const initial: EngineState = {
  connection: "connecting",
  engine: "",
  stationView: { view: "scene" },
  runDefaults: {},
  toolkits: [],
  blocks: [],
  connectors: {},
  objects: [],
  analyses: [],
  entities: {},
  view: { mode: "3d" },
  loaded: null,
  opened: 0,
  station: null,
  variables: [],
  starter: { graph: null, station: null, variables: [] },
  remoteVariables: [],
  remoteSource: "",
  pageVariables: [],
  pageSource: "",
  varValues: {},
  varError: null,
  run: null,
  traces: new TraceStore(),
  sceneHistory: new ReplayStore(),
  replay: null,
  playback: { speed: 1, loop: false },
  traceVersion: 0,
  latest: {},
  vectorComponents: {},
  active: [],
  sampleTimes: {},
  failed: [],
  queued: [],
  cached: [],
  progress: {},
  metrics: {},
  monitorStates: {},
  frames: {},
  logs: [],
};

export type SignalMsg = Extract<ServerMsg, { type: "signal" }>;
export type FrameMsg = Extract<ServerMsg, { type: "frame" }>;
export type MetricSeries = { points: [number, number][]; unit?: string };
export type MonitorReading = { state: MonitorState; t: number; v?: number };

/** Max points kept per metric series (the oldest go first). */
export const MAX_METRIC_POINTS = 2000;
/** What a replay control asks for (#284): the app's own, not the station's. */
export type ReplayAction =
  | { type: "replay.start" }
  | { type: "replay.exit" }
  | { type: "replay.seek"; t: number }
  | { type: "replay.step"; direction: 1 | -1 }
  | { type: "replay.play"; playing: boolean }
  | { type: "replay.speed"; speed: number }
  | { type: "replay.loop"; loop: boolean }
  | { type: "replay.advance"; dt: number }
  | { type: "replay.load"; record: ReplayRecord };

/** A flow file opened from File › Open, its overrides applied (project.ts): the page's own, not the station's. */
export type Opened = { flow: Graph; station: Station | null; variables: Variables };
export type OpenAction = { type: "file.open"; opened: Opened };

export type Action =
  | ServerMsg
  | ReplayAction
  | OpenAction
  | { type: "signals"; list: SignalMsg[] }
  | { type: "reset" }
  | { type: "connection"; value: EngineState["connection"] }
  /** The page's own edit of what the station keeps without sending back. */
  | { type: "edit"; station?: Station; variables?: Variables }
  /** Julix's variables as the page's server has them. */
  | { type: "variables.page"; source: string; variables: Variables };

/** Max Console lines kept in memory. */
export const MAX_LOGS = 200;

/**
 * Return all toolkits that are required by the current station or by missing blocks in the
 * open graph/project and are not currently installed.
 */
export function missingRequiredToolkits(
  toolkits: ToolkitStatus[],
  missingBlockTypes: Iterable<string> = [],
): ToolkitStatus[] {
  const missingTypes = new Set(missingBlockTypes);
  return toolkits.filter((t) => !t.installed && (t.required || !!t.blocks?.some((type) => missingTypes.has(type))));
}

/** The word for what the last run says of a block, if anything: failed, running, queued, cached (done says nothing). */
export function runWord(
  states: {
    active: ReadonlySet<string>;
    failed: ReadonlySet<string>;
    queued: ReadonlySet<string>;
    cached: ReadonlySet<string>;
  },
  id: string,
): "failed" | "running" | "queued" | "cached" | undefined {
  if (states.failed.has(id)) return "failed";
  if (states.active.has(id)) return "running";
  if (states.queued.has(id)) return "queued";
  if (states.cached.has(id)) return "cached";
  return undefined;
}

function pushLog(logs: EngineState["logs"], entry: EngineState["logs"][number]): EngineState["logs"] {
  return [...logs.slice(-(MAX_LOGS - 1)), entry];
}

const clampTime = (t: number, from: number, to: number) => Math.min(to, Math.max(from, Number.isFinite(t) ? t : from));

/** The replay the run allows, at `t`: its samples and its Station's moves (#289); null when it has neither. */
function replayAt(s: EngineState, t: number): ReplayState | null {
  const span = runSpan(s.traces, s.sceneHistory);
  if (!span) return null;
  const [from, to] = span;
  return { active: true, playing: false, time: clampTime(t, from, to), from, to };
}
/** The replay going on, else one at the run's end: a scrub, Play or a speed starts one. */
const replayOf = (s: EngineState) => s.replay ?? replayAt(s, runSpan(s.traces, s.sceneHistory)?.[1] ?? 0);

/** What each message and action does to the state: one handler per type, picked by `reduce`. */
const handlers: { [K in Action["type"]]?: (s: EngineState, m: Extract<Action, { type: K }>) => EngineState } = {
  reset: (s) => {
    // A new URL may be a different station: drop everything the old one sent, keeping Console logs.
    return {
      ...initial,
      logs: s.logs,
      traces: s.traces,
      traceVersion: s.traceVersion + 1,
      pageVariables: s.pageVariables,
      pageSource: s.pageSource,
      playback: s.playback,
    };
  },
  connection: (s, m) => {
    if (m.value !== "closed") return { ...s, connection: m.value };
    if (s.connection === "open") {
      // Lost an open connection: a run in flight won't report back.
      const run = s.run?.status === "running" ? { ...s.run, status: "failed" as const } : s.run;
      const logs = pushLog(s.logs, { level: "warn", text: "connection lost, reconnecting…" });
      return { ...s, connection: "closed", run, logs };
    }
    if (s.connection === "connecting" && s.logs.at(-1)?.text !== "waiting for station, reconnecting…") {
      return {
        ...s,
        connection: "closed",
        logs: pushLog(s.logs, { level: "warn", text: "waiting for station, reconnecting…" }),
      };
    }
    return { ...s, connection: "closed" };
  },
  hello: (s, m) => {
    const text = `connected to ${m.engine}`;
    let logs = s.logs.at(-1)?.text === text ? s.logs : pushLog(s.logs, { level: "info", text });
    // The same station back (#298): it sends its starter again, which would replace the page's flow, Station and
    // variables. Another station on the URL takes its own starter.
    const same = !!s.engine && s.engine === m.engine;
    const graph = same && s.loaded ? s.loaded : undefined;
    const station = same && s.station !== s.starter.station && s.station ? s.station : undefined;
    const variables = same && s.variables !== s.starter.variables ? s.variables : undefined;
    const kept = [station && "Station", variables && "variables"].filter(Boolean).join(" and ");
    if (kept)
      logs = pushLog(logs, { level: "info", text: `kept the page's ${kept} and sent them back to ${m.engine}` });
    return {
      ...s,
      back:
        kept || graph
          ? {
              n: (s.back?.n ?? 0) + 1,
              ...(graph ? { graph } : {}),
              ...(station ? { station } : {}),
              ...(variables ? { variables } : {}),
            }
          : undefined,
      ...(s.engine && !same ? { starter: initial.starter } : {}),
      engine: m.engine,
      version: m.version,
      native: m.native,
      stationView: m.station ?? { view: "scene" },
      runDefaults: m.run ?? {},
      toolkits: m.toolkits ?? s.toolkits,
      flows: m.flows,
      workspace: m.workspace,
      logs,
    };
  },
  "toolkits.status": (s, m) => {
    return { ...s, toolkits: m.toolkits, ...(m.changed ? { toolkitChange: { ...m.changed } } : {}) };
  },
  catalog: (s, m) => {
    return {
      ...s,
      blocks: m.blocks,
      connectors: m.connectors ?? {},
      objects: m.objects ?? [],
      board: m.board,
      analyses: m.analyses ?? [],
    };
  },
  scene: (s, m) => {
    const entities = Object.fromEntries(m.entities.map((e) => [e.id, e]));
    // A run's scene comes after its run.started: its replay starts from it, as its patches say only what changed (#126).
    if (s.run?.status === "running") s.sceneHistory.reset(entities);
    return { ...s, entities, view: m.view ?? s.view };
  },
  "graph.load": (s, m) => {
    return { ...s, loaded: s.back?.graph ?? m.graph, starter: { ...s.starter, graph: m.graph } };
  },
  "station.load": (s, m) => {
    return { ...s, station: s.back?.station ?? m.station, starter: { ...s.starter, station: m.station } };
  },
  "variables.load": (s, m) => {
    return { ...s, variables: s.back?.variables ?? m.variables, starter: { ...s.starter, variables: m.variables } };
  },
  edit: (s, m) => {
    return { ...s, ...(m.station ? { station: m.station } : {}), ...(m.variables ? { variables: m.variables } : {}) };
  },
  "variables.remote": (s, m) => {
    // A message without a list (or a malformed one) means none, never `undefined`.
    return {
      ...s,
      remoteVariables: Array.isArray(m.variables) ? m.variables : [],
      remoteSource: typeof m.source === "string" ? m.source : "",
    };
  },
  "variables.page": (s, m) => {
    return { ...s, pageVariables: m.variables, pageSource: m.source };
  },
  "psf.load": (s, m) => {
    // the flow file the station was started with (--psf): App opens it on the starter, as File › Open does
    return { ...s, served: { ...(m.name ? { name: m.name } : {}), psf: m.psf } };
  },
  "file.open": (s, m) => {
    return {
      ...s,
      loaded: m.opened.flow,
      station: m.opened.station ?? s.station,
      variables: m.opened.variables,
      opened: s.opened + 1,
    };
  },
  "variables.values": (s, m) => {
    return { ...s, varValues: m.values, varError: m.error ? { text: m.error, at: m.at } : null };
  },
  "variables.patch": (s, m) => {
    return { ...s, varValues: { ...s.varValues, ...m.values } };
  },
  "scene.patch": (s, m) => {
    // During a run, keep the patch on the run clock: that is what replay puts back (#284).
    // The run's clock follows it too: a flow with no Scope has no signal to say where the run is (#289).
    const running = s.run?.status === "running" ? s.run : null;
    if (running) s.sceneHistory.add(m.t ?? running.simTime ?? 0, m.entities);
    const entities = { ...s.entities };
    for (const p of m.entities) if (entities[p.id]) entities[p.id] = { ...entities[p.id], ...p };
    const run =
      running && m.t !== undefined && Number.isFinite(m.t)
        ? { ...running, simTime: Math.max(running.simTime ?? 0, m.t) }
        : s.run;
    return { ...s, entities, run };
  },
  "run.queued": (s, m) => ({ ...s, run: { id: m.run, progress: 0, status: "running", waiting: true } }),
  "run.started": (s, m) => {
    s.sceneHistory.reset(s.entities);
    return {
      ...s,
      sceneHistory: s.sceneHistory,
      replay: null,
      run: { id: m.run, progress: 0, status: "running", startedAt: Date.now(), simTime: 0 },
      traceVersion: s.traceVersion + 1,
      latest: {},
      vectorComponents: {},
      active: [],
      failed: [],
      queued: [],
      cached: [],
      progress: {},
      metrics: {},
      monitorStates: {},
      frames: {},
      sampleTimes: {}, // the run's come in run.sample_times; a run with none (a run-once) leaves none
    };
  },
  "run.progress": (s, m) => {
    return s.run?.id === m.run ? { ...s, run: { ...s.run, progress: m.fraction } } : s;
  },
  "run.finished": (s, m) => {
    // What never got its turn (the run failed or was cancelled first) is no longer waiting.
    return s.run?.id === m.run
      ? {
          ...s,
          run: {
            ...s.run,
            waiting: undefined,
            status: m.status,
            integrated: m.integrated,
            error: m.error,
            results: m.results,
          },
          active: [],
          queued: [],
        }
      : s;
  },
  "run.sample_times": (s, m) => {
    return s.run?.id === m.run ? { ...s, sampleTimes: m.nodes } : s;
  },
  "run.speed": (s, m) => {
    // The run took a new speed (#219): from here on it paces at it.
    if (!s.run || s.run.status !== "running" || (m.run !== undefined && m.run !== s.run.id)) return s;
    return {
      ...s,
      run: {
        ...s.run,
        speed: m.speed,
        pacedFrom: { at: Date.now(), simTime: s.run.simTime, progress: s.run.progress },
      },
    };
  },
  "node.state": (s, m) => {
    // A block is in one of active, queued and cached at a time (done: none); failed stays.
    const without = (list: string[]) => list.filter((id) => id !== m.node);
    const add = (list: string[], state: string) => (m.state === state ? [...without(list), m.node] : without(list));
    const failed = m.state === "failed" ? add(s.failed, "failed") : s.failed;
    return {
      ...s,
      active: add(s.active, "running"),
      queued: add(s.queued, "queued"),
      cached: add(s.cached, "cached"),
      failed,
    };
  },
  "node.progress": (s, m) => {
    return { ...s, progress: { ...s.progress, [m.node]: m.fraction } };
  },
  metric: (s, m) => {
    const series = s.metrics[m.node] ?? {};
    const before = series[m.series]?.points ?? [];
    const points: [number, number][] = [...before.slice(-(MAX_METRIC_POINTS - 1)), [m.x, m.y]];
    const one: MetricSeries = m.unit ? { points, unit: m.unit } : { points };
    return { ...s, metrics: { ...s.metrics, [m.node]: { ...series, [m.series]: one } } };
  },
  "monitor.state": (s, m) => {
    const reading: MonitorReading = m.v === undefined ? { state: m.state, t: m.t } : { state: m.state, t: m.t, v: m.v };
    const ports = { ...s.monitorStates[m.node], [m.port ?? "in"]: reading };
    return { ...s, monitorStates: { ...s.monitorStates, [m.node]: ports } };
  },
  frame: (s, m) => {
    return { ...s, frames: { ...s.frames, [m.node]: m } };
  },
  signal: (s, m) => {
    // Its history is in `traces` already (useEngine adds it as it arrives); here only the
    // latest value, for readouts.
    const latest = { ...s.latest, [m.node]: m.v };
    const vectorComponents = m.components ? { ...s.vectorComponents, [m.node]: m.components } : s.vectorComponents;
    const run = s.run ? { ...s.run, simTime: Math.max(s.run.simTime ?? 0, m.t) } : s.run;
    return { ...s, run, latest, vectorComponents };
  },
  signals: (s, m) => {
    let out = s;
    for (const one of m.list) out = reduce(out, one);
    return { ...out, traceVersion: s.traceVersion + 1 };
  },
  log: (s, m) => {
    const logs = pushLog(s.logs, { level: m.level, text: m.text, node: m.node, ...(m.msg ? { msg: m.msg } : {}) });
    // an error that names no block, while a run runs: why the run fails, if it does
    const run = m.level === "error" && !m.node && s.run?.status === "running" ? { ...s.run, logged: m.text } : s.run;
    return { ...s, logs, run };
  },
  "replay.start": (s) => {
    const replay = replayAt(s, runSpan(s.traces, s.sceneHistory)?.[1] ?? 0);
    return replay ? { ...s, replay } : s;
  },
  "replay.exit": (s) => {
    return s.replay ? { ...s, replay: null } : s;
  },
  "replay.seek": (s, m) => {
    const r = replayOf(s);
    return r ? { ...s, replay: { ...r, playing: false, time: clampTime(m.t, r.from, r.to) } } : s;
  },
  "replay.step": (s, m) => {
    const r = replayOf(s);
    if (!r) return s;
    // the samples' spacing, else the Station's frames' (a flow with no Scope), else the station's dt
    const dt = s.traces.step(s.sceneHistory.step() ?? s.runDefaults.dt ?? 0.01);
    return { ...s, replay: { ...r, playing: false, time: clampTime(r.time + m.direction * dt, r.from, r.to) } };
  },
  "replay.play": (s, m) => {
    const r = replayOf(s);
    if (!r) return s;
    // Play from where it is; at the end, play the run again from the start.
    const atEnd = r.time >= r.to;
    const time = m.playing && atEnd ? r.from : r.time;
    return { ...s, replay: { ...r, playing: m.playing, time } };
  },
  "replay.speed": (s, m) => {
    const r = replayOf(s);
    return r && Number.isFinite(m.speed) && m.speed > 0
      ? { ...s, replay: r, playback: { ...s.playback, speed: m.speed } }
      : s;
  },
  "replay.loop": (s, m) => {
    const r = replayOf(s);
    return r ? { ...s, replay: r, playback: { ...s.playback, loop: m.loop } } : s;
  },
  "replay.advance": (s, m) => {
    if (!s.replay?.playing) return s;
    const { from, to } = s.replay,
      { speed, loop } = s.playback;
    const ahead = s.replay.time + Math.max(0, m.dt) * speed;
    // looping, at or past the end goes on from the start (by as much as it went past): frames of
    // 1/60 s at 10× land on the end exactly, and stopping there would end the loop
    if (loop && ahead >= to)
      return { ...s, replay: { ...s.replay, time: to > from ? from + ((ahead - from) % (to - from)) : from } };
    const time = clampTime(ahead, from, to);
    return { ...s, replay: { ...s.replay, time, playing: time < to } };
  },
  "replay.load": (s, m) => {
    // A saved run takes the place of this session's history, and opens at its end.
    // A record with no signals (a flow with no Scope, #289) leaves no samples of the last run behind.
    if (m.record.channels?.length) s.traces.load(m.record.channels);
    else {
      s.traces.clear();
      for (const one of m.record.signals ?? []) s.traces.add(one);
    }
    s.sceneHistory.reset(m.record.scene?.base ?? {});
    for (const frame of m.record.scene?.frames ?? []) s.sceneHistory.add(frame.t, frame.entities);
    // a record that thinned says so (#289): the notch's ⋯ tells it as it would have for the run
    s.sceneHistory.thinned = Math.max(s.sceneHistory.thinned, m.record.scene?.thinned ?? 1);
    const span = runSpan(s.traces, s.sceneHistory);
    if (!span) return s;
    const [from, to] = span;
    const said = m.record.run?.status;
    const status: RunState["status"] = said === "failed" || said === "cancelled" ? said : "done";
    const run: RunState = {
      id: m.record.run?.id ?? "record",
      progress: 1,
      status,
      startedAt: m.record.run?.started,
      simTime: to,
    };
    return {
      ...s,
      run,
      replay: { active: true, playing: false, time: to, from, to },
      traceVersion: s.traceVersion + 1,
    };
  },
};

export function reduce(s: EngineState, m: Action): EngineState {
  // own keys only: a type such as "constructor" is unknown, not Object's
  if (Object.hasOwn(handlers, m.type)) return (handlers[m.type] as (s: EngineState, m: Action) => EngineState)(s, m);
  const type = (m as { type?: unknown }).type;
  return { ...s, logs: pushLog(s.logs, { level: "warn", text: `ignored unknown message type "${String(type)}"` }) };
}

const RETRY_MS = 1000;

/**
 * One WebSocket to a station that speaks protocol v0. Reconnects when the station
 * goes away; on reconnect the station resends catalog, scene and starter graph. To the same station only: its hello
 * says who it is (`server`, new each start, kept by a restart), and another on the address (another session's
 * scratchpad, another Paperboat home's) is taken no further. The kit's ServerGone says so (#395).
 */
export function useEngine(url: string) {
  // Each engine has its own trace store; the reducer only carries it along.
  const [state, dispatch] = useReducer(reduce, initial, (i) => ({ ...i, traces: new TraceStore() }));
  const traces = state.traces;
  const socket = useRef<WebSocket | null>(null);
  // The socket whose station said its hello and is the page's own (#395): the page sends on it only, so nothing goes to
  // whoever answers the address before it said who it is.
  const heard = useRef<WebSocket | null>(null);
  // Who else hears every message as it arrives (a web station relays them to its page).
  const listeners = useRef(new Set<(m: ServerMsg) => void>());

  useEffect(() => {
    // Sockets from an earlier URL can still fire events after cleanup; `stopped` mutes them.
    let stopped = false;
    let retry: number | undefined;
    let pending: SignalMsg[] = [];
    let frame: number | undefined;
    const flush = () => {
      if (frame !== undefined) cancelAnimationFrame(frame);
      frame = undefined;
      if (!pending.length) return;
      const list = pending;
      pending = [];
      dispatch({ type: "signals", list });
    };
    // Live variables from Julix come on the WebSocket: the station sends them as a client opens and whenever
    // they change (#175).
    const connect = () => {
      if (serverReplaced(url)) return;
      const ws = new WebSocket(url);
      socket.current = ws;
      heard.current = null;
      dispatch({ type: "connection", value: "connecting" });
      // open once its station said who it is (its hello comes first), not when the socket opens
      ws.onmessage = (e) => {
        if (stopped) return;
        try {
          const msg = JSON.parse(e.data) as ServerMsg;
          if (serverReplaced(url) || (msg.type === "hello" && msg.server && !heardServer(url, msg.server))) {
            ws.close(); // another station: nothing of it reaches the page, nothing of the page reaches it
            return;
          }
          if (heard.current !== ws) {
            heard.current = ws;
            dispatch({ type: "connection", value: "open" });
          }
          if (msg.type === "signal" || msg.type === "signals") {
            // Plots read the store; React hears of a frame's samples once (#37). A station sends
            // samples taken faster than every 30 ms as one `signals` batch.
            for (const one of msg.type === "signals" ? msg.list : [msg]) {
              traces.add(one);
              pending.push(one);
            }
            frame ??= requestAnimationFrame(flush);
          } else {
            flush();
            if (msg.type === "run.started") traces.clear();
            dispatch(msg);
          }
          for (const listen of listeners.current) listen(msg);
        } catch (err) {
          dispatch({
            type: "log",
            level: "error",
            text: `bad message from station: ${err instanceof Error ? err.message : String(err)}`,
          });
        }
      };
      ws.onclose = () => {
        if (heard.current === ws) heard.current = null;
        if (stopped) return;
        dispatch({ type: "connection", value: "closed" });
        retry = window.setTimeout(connect, RETRY_MS);
      };
    };
    dispatch({ type: "reset" });
    if (!url) return; // a flow opened without a station (?nostation): nothing to connect to
    connect();
    return () => {
      stopped = true;
      if (frame !== undefined) cancelAnimationFrame(frame);
      window.clearTimeout(retry);
      const ws = socket.current;
      if (ws?.readyState === WebSocket.CONNECTING) {
        // Closing a connecting socket logs a browser warning; close it once it is open.
        ws.addEventListener("open", () => ws.close(), { once: true });
      } else if (ws?.readyState === WebSocket.OPEN) {
        ws.close();
      }
    };
  }, [url, traces]);

  // Julix's variables through the page's server, which Julix shares with as with a station: the page has them with no
  // station, and its station gets them as soon as it connects (a station Julix hasn't found yet, or never will).
  useEffect(() => {
    if (GUEST) return;
    let stopped = false;
    const poll = async () => {
      try {
        const response = await serverFetch("/__paperboat/variables.remote", { cache: "no-store" }, PAGE_SERVER);
        if (!response.ok) return;
        const body = (await response.json()) as { source?: string; variables?: Variables };
        if (!stopped && Array.isArray(body.variables))
          dispatch({ type: "variables.page", source: body.source ?? "", variables: body.variables });
      } catch {
        // not served by the engine (a test page), or between restarts: the next tick tries again
      }
    };
    void poll();
    const timer = window.setInterval(() => void poll(), 1000);
    return () => {
      stopped = true;
      window.clearInterval(timer);
    };
  }, []);
  // The same station back (#298): the page's own variables, then its Station (the scene is built with them), as File ›
  // Open tells them; the station handles them after the starter it sends on connect.
  const backN = state.back?.n;
  useEffect(() => {
    const back = state.back;
    const ws = heard.current;
    if (!back || state.connection !== "open" || ws?.readyState !== WebSocket.OPEN) return;
    if (back.variables) ws.send(JSON.stringify({ type: "variables.set", variables: back.variables }));
    if (back.station) ws.send(JSON.stringify({ type: "station.set", station: back.station }));
  }, [backN]); // eslint-disable-line react-hooks/exhaustive-deps -- once per return
  const handed = useRef("[]"); // the list this connection's station last had from the page
  useEffect(() => {
    if (state.connection !== "open") {
      handed.current = "[]";
      return;
    }
    const list = JSON.stringify(state.pageVariables);
    if (list === handed.current) return;
    handed.current = list;
    // as Julix sends them: the station keeps this connection's list apart, and drops it when the page goes
    heard.current?.send(
      JSON.stringify({ type: "variables.set", source: state.pageSource || "julix", variables: state.pageVariables }),
    );
  }, [state.connection, state.pageVariables, state.pageSource]);

  // Playback (#284): while a replay plays, advance its clock once per frame. The reducer stops it
  // at the end; a scrub or a speed change does not restart the loop.
  useEffect(() => {
    if (!state.replay?.active || !state.replay.playing) return;
    let frame = 0;
    let last = performance.now();
    const tick = (now: number) => {
      const dt = Math.min((now - last) / 1000, 0.25); // a background tab resumes where it left off
      last = now;
      dispatch({ type: "replay.advance", dt });
      frame = requestAnimationFrame(tick);
    };
    frame = requestAnimationFrame(tick);
    return () => cancelAnimationFrame(frame);
  }, [state.replay?.active, state.replay?.playing]);

  const send = useCallback((m: ClientMsg) => {
    if (heard.current?.readyState === WebSocket.OPEN) heard.current.send(JSON.stringify(m));
    // The station keeps the list it is told and doesn't send it back: the page holds it too.
    if (m.type === "variables.set" && !m.source) dispatch({ type: "edit", variables: m.variables });
    if (m.type === "station.set") dispatch({ type: "edit", station: m.station });
  }, []);

  /** Hear every message from the station; returns the unsubscribe. */
  const subscribe = useCallback((listen: (m: ServerMsg) => void) => {
    listeners.current.add(listen);
    return () => void listeners.current.delete(listen);
  }, []);

  /** Append a line to the Console from UI-side actions (even before the first run). */
  const log = useCallback((level: "info" | "warn" | "error", text: string, node?: string) => {
    dispatch({ type: "log", level, text, ...(node ? { node } : {}) });
  }, []);

  /** Open a flow file: the canvas, the station's objects and the variables become the file's; the station is told, the
   *  variables first (the scene is built with them). */
  const open = useCallback((o: Opened) => {
    dispatch({ type: "file.open", opened: o });
    const tell = (m: ClientMsg) =>
      heard.current?.readyState === WebSocket.OPEN && heard.current.send(JSON.stringify(m));
    tell({ type: "variables.set", variables: o.variables });
    if (o.station) tell({ type: "station.set", station: o.station });
  }, []);

  /** The replay's controls (#284): the app's own, not sent to the station. */
  const replay = {
    start: () => dispatch({ type: "replay.start" }),
    exit: () => dispatch({ type: "replay.exit" }),
    seek: (t: number) => dispatch({ type: "replay.seek", t }),
    step: (direction: 1 | -1) => dispatch({ type: "replay.step", direction }),
    play: (playing: boolean) => dispatch({ type: "replay.play", playing }),
    speed: (speed: number) => dispatch({ type: "replay.speed", speed }),
    loop: (loop: boolean) => dispatch({ type: "replay.loop", loop }),
    load: (record: ReplayRecord) => dispatch({ type: "replay.load", record }),
  };

  return { state, send, subscribe, log, replay, open };
}

/** The Station's scene as the kit's stage draws it: at the replay playhead, else live. The page never asks for binary
 *  frames (no ?binary=1), so a mesh's arrays are plain numbers, as the stage takes them. */
export const sceneOf = (s: EngineState): Record<string, StageEntity> =>
  (s.replay?.active ? s.sceneHistory.entitiesAt(s.replay.time) : s.entities) as Record<string, StageEntity>;
