// Simplicial's page (agent-docs/rebrand/apps/simplicial): the bar (lockup, menus, the workspace well, the view
// mode, the Console and Panels keys: Bar.tsx), the page rail in Navigator, the three pages laid out by the view
// mode, the Variables card, the run notch, the Console window, the floating search and Settings (SettingsWindow.tsx: the theme is there). The parts are the kit's
// (@paperboatlab/ui); the station speaks paperboat/0 (engine.ts). Until a station says hello: the splash, and
// once the first try finds none, Choose a station over it (StationPicker.tsx).
// The Flow canvas (flow/FlowEditor.tsx) edits the nodes and wires held here: a run sends them, undo steps them; its Add block
// opens the block library (flow/BlockLibrary.tsx), `/` quick add at the cursor. The
// Board (board/Board.tsx, the kit's) shows an instrument for each monitor block among them, laid out by the flow's
// layout (kept in its .psf) or the station's.
// Background news (the station lost and back, a run's fault) comes as toasts (news.ts), kept by the bar's
// Notifications key.
// The one file workflow (plans/2026-11-26_11-05_one_file_workflow.md): Simplicial works in a folder or a hub (the page's
// server keeps which, hubs.ts); the bar's well after the menu bar names it, the File menu is the kit's, and with no flow
// open the station page (StationPage.tsx: the Start area) fills the bay. In a hub, Open and Save as are our picker over it; outside one, the system's dialogs in a
// Paperboat window (`shell()`), else a typed path and a download. Recent and the theme are the store every app shares.
import {
  describe,
  ConsoleWindow,
  DocsScope,
  HelpScope,
  ExampleBanner,
  PageRail,
  Search,
  Split,
  Toasts,
  EXAMPLES_TO_INSTALL_LABEL,
  exampleCommands,
  exampleFromUrl,
  exampleLine,
  examplePackage,
  typeLine,
  useEngineNotices,
  useFocusMode,
  usePanelFit,
  usePanelWidth,
  useScale,
  useShortcuts,
  useTheme,
  useToasts,
  pageZoom,
  maxSize,
  readStored,
  writeStored,
  valueText,
  type NotchHandle,
  type SearchItem,
  type Theme,
  type Toast,
} from "@paperboatlab/ui";
import { checkSaveBindings, renameDefinitions, renameBindings } from "./flow/variableBindings.ts";
import { useLiveFlow } from "./flow/liveFlow.ts";
import { engineListen, makeMachine } from "./engineNotices.ts";
import { useScreenshot } from "@paperboatlab/ui/annotate";
import {
  Morph,
  ServerGone,
  useSettings,
  WorkspaceWell,
  baseName,
  fileMenu,
  hubCommands,
  openInApp as openPage,
  recentFor,
  reloadAt,
  recentMenu,
  shell,
  tilde,
  type Opening,
  type RecentEntry,
  type LoadedSettings,
  type Workspace,
} from "@paperboatlab/ui/workspace";
import { useEdgesState, useNodesState, useReactFlow, type FitViewOptions } from "@xyflow/react";
import { useCallback, useEffect, useMemo, useReducer, useRef, useState, type CSSProperties } from "react";
import { BoardPanel } from "./board/BoardPanel.tsx";
import { dropBrowserLayout, openingLayout, useBoardLayout } from "./board/boardLayout.ts";
import { monitorIdsOf, useBoardWiring } from "./board/boardWiring.ts";
import { useEngine } from "./engine.ts";
import { runSpan, thinNote } from "./replay.ts";
import { useNews } from "./news.ts";
import { HELP, docsAt, failed as failure, news, openDocs, toast } from "./docs.ts";
import type { MessageId, Values } from "./messages.ts";
import { addableBlocks, blockItems, searchItems } from "./searchItems.ts";
import { StationPicker, useStations } from "./StationPicker.tsx";
import { StationPage } from "./StationPage.tsx";
import {
  flowsOnPackage,
  flowsOnScratchpad,
  openFirst,
  providesOf,
  SCRATCHPAD_LINE,
  SCRATCHPAD_NAME,
  type FlowItem,
} from "./stationPage.ts";
import { importedWhere, readPicked, stationInHub, stationWords, type Picked } from "./importFlow.ts";
import { bindable, liveOf, renamedIn } from "./variableEdits.ts";
import { Variables } from "./Variables.tsx";
import { StationPanel, useStationView } from "./station/StationPanel.tsx";
import {
  openStation,
  remember,
  sameRunningStation,
  connectedSharedScratchpad,
  SCRATCHPAD_PORT,
  scratchpadTaken,
  stationPortOf,
  type Found,
} from "./stations.ts";
import { useCanvasSync } from "./flow/canvasSync.ts";
import { useRunMarks } from "./flow/runMarks.ts";
import type { FlowControls } from "./flow/FlowEditor.tsx";
import { FlowPanel } from "./flow/FlowPanel.tsx";
import { selectOnly, shownLevel } from "./flow/pickBlock.ts";
import { BlockLibrary } from "./flow/BlockLibrary.tsx";
import { subsystemCards, type SubsystemCard } from "./flow/librarySearch.ts";
import { toFlow, toGraph } from "./flow/flowGraph.ts";
import { MaskDialog } from "./flow/MaskDialog.tsx";
import { resolveMasks } from "./flow/pss.ts";
import { MAKE_LABEL, MAKE_WHY } from "./make.ts";
import { collapseLinks } from "./flow/pssLinks.ts";
import { canArrangeFlow } from "./flow/flowLayout.ts";
import { isBlock, type FlowNode, type Wire } from "./flow/flowModel.ts";
import { fileItems, NO_STATION, PAGES, PANES, registry, type Page, type Pane } from "./menus.ts";
import {
  besidePath,
  buildProject,
  diff,
  mergeOverrides,
  opened as onStarter,
  relPath,
  stationOf,
  type Misfit,
} from "./project.ts";
import { useProject } from "./projectSession.ts";
import { SettingsWindow } from "./SettingsWindow.tsx";
import { RunNotch } from "./RunNotch.tsx";
import { RunSettingsDialog } from "./RunSettingsDialog.tsx";
import { SaveResultsDialog, type SaveResultsAsk } from "./SaveResultsDialog.tsx";
import { saveBody, savedText, whyNoResults, type ResultsChoice } from "./saveResults.ts";
import { fidelity } from "./runNotch.ts";
import { Toolkits } from "./Toolkits.tsx";
import {
  clearRecent,
  writeFlowText,
  listSubsystems,
  findStation,
  getWorkspace,
  listedAt,
  listHub,
  listHubs,
  manageRuntimes,
  openInMalachite,
  readFlow,
  rootOf,
  runningStations,
  saveResults,
  settingsIO,
  setWorkspace,
  PAGE_SERVER,
  stationLog,
  stem,
  TYPES,
  writeFlow,
  UnconfirmedWrite,
  writeShot,
  type Finding,
  type OpenedFile,
  type Place,
  type Running,
  type Root,
  type HubEntry,
} from "./hubs.ts";
import {
  apartNote,
  fromSearch,
  lookedList,
  movedNote,
  openedChanged,
  refOf,
  sameStationReference,
  sharedStation,
  sharedPackage,
  named,
  otherWay,
  toSearch,
  versionNote,
  type Note,
} from "./stationLink.ts";
import type { RunSettings, StationFlow, StationFlow0, StationRef } from "./protocol.ts";
import type { Dialog as PageDialog } from "./state/dialogs.ts";
import { drawersOf } from "./state/layout.ts";
import { LOOK_W, PAGES_MIN, rowOf, VARS_W } from "./windowLayout.ts";
import { editLock, linkedLock, READ_ONLY, whyNoRun } from "./locks.ts";
import { Review } from "./Review.tsx";
import { ProjectNotice } from "./ProjectNotice.tsx";
import { StationSplash } from "./StationSplash.tsx";
import { WorkflowDialogs } from "./WorkflowDialogs.tsx";
import { UnsavedAsk, useGuard } from "./unsaved.tsx";
import { AboutWindow } from "./AboutWindow.tsx";
import { Bar } from "./Bar.tsx";
import { useStationStart } from "./stationStart.ts";
import { useExampleOffer } from "./exampleOffer.ts";
import { useExampleCopy } from "./exampleCopy.ts";
import { usePageKeys } from "./pageKeys.ts";
import { useServedFlow } from "./servedFlow.ts";
import { useOpenOnStart } from "./openOnStart.ts";
import {
  cantFindNotice,
  notThisNotice,
  openStationNotice,
  otherScratchpadNotice,
  otherStationNotice,
  startedOtherNotice,
} from "./flowNotices.ts";
import { useWorkspace } from "./workspace.ts";
import { GUEST, APP_BASE, HUB_BASE } from "./hubs.ts";
import { useSharedHub, HubPeople } from "@paperboatlab/ui/workspace";
import { People } from "./People.tsx";
import { useHubPresence, filePeopleMap } from "./presence.ts";
import { useHubFiles } from "./hubFiles.tsx";
import { apartFrom, downloadable, saveName, writtenRef } from "./saving.ts";
import { stationSwitch } from "./stationSwitch.ts";
import { useFileNeeds } from "./fileNeeds.tsx";
import { useSubsystemFiles } from "./flow/subsystemFiles.tsx";
import { useLayout, usePage, useWorkflow } from "./state/page.tsx";

/** What the address asks for (stationLink.ts): the station, a flow to open on it (`?open=`), or the flow without one. */
const requested = fromSearch(location.search);
const stationPort = document.documentElement.dataset.station;
const OPENING = GUEST
  ? {
      ...requested,
      start: undefined,
      station: stationPort ? `${APP_BASE}/ws/station/${stationPort}` : undefined,
      nostation: !stationPort || requested.nostation,
    }
  : requested;
/** The example this window opened where it is, as its address says (`paperboat example open`, paperboat#75). */
const EXAMPLE = exampleFromUrl(location.search);
const WITHOUT = !!OPENING.nostation;
/** The window's address names no station, flow or start: `paperboat app open` and `example open`'s. */
const BARE = !OPENING.station && !OPENING.open && !OPENING.start && !WITHOUT;
/** The station: ?station=ws://host:port, else the page's own host (the engine serves the page and the socket on one port). */
const URL_ = WITHOUT ? "" : (OPENING.station ?? (location.host ? `ws://${location.host}` : "ws://localhost:51301"));
const PORT = stationPortOf(URL_);
const ISSUES = "https://github.com/paperboatlab/simplicial/issues/new";
const placeFromRunning = (station: Running): Place => {
  const scratchpad = station.engine === "scratchpad" && station.path === undefined;
  return {
    where: station.path ? "path" : "running",
    path: station.path ?? "",
    name: station.engine,
    ...(!scratchpad && station.version !== undefined ? { version: station.version } : {}),
    ...(!scratchpad && station.sha256 !== undefined ? { sha256: station.sha256 } : {}),
    port: station.port,
  };
};

/** The Flow fitted with room round it, clear of the canvas tools and the run notch at its foot. */
const FIT: FitViewOptions = { padding: { top: "32px", left: "32px", right: "32px", bottom: "56px" }, maxZoom: 1.2 }; // clear of the canvas tools
const BOARD_HEIGHT = 330,
  BOARD_HEIGHT_MIN = 200,
  BOARD_PAGES_MIN = 240,
  BOARD_HEIGHT_KEY = "paperboat.height:simplicial.commander.board";

export function App({ settings: loaded }: { settings: LoadedSettings }) {
  const { state, send, subscribe, log, open: openFlow, replay } = useEngine(URL_);
  const notes = useToasts();
  // Podman starting, failing or lacking its machine, and a lease that runs natively (paperboat#663): said once, as toasts
  const engineEvents = useMemo(() => engineListen(subscribe), [subscribe]);
  useEngineNotices(engineEvents, {
    show: notes.show,
    dismiss: notes.dismiss,
    app: "simplicial",
    makeMachine: () => makeMachine(subscribe, send),
  });
  // a toolkit changed anywhere (paperboat#258): Restart station loads its new blocks
  const restartStation = useCallback(() => send({ type: "station.restart" }), [send]);
  useNews(state, notes.show, restartStation);
  // every app's settings ($PAPERBOAT_HOME/settings.json through the kit's schema), live: a change anywhere shows here
  const [shared, set] = useSettings(settingsIO, loaded);
  const theme = shared.theme;
  useTheme(theme);
  useScale(shared.scale);
  /** The theme picked here (View › Theme): every app's, at once. */
  const pickTheme = (t: Theme) => set("theme", t);
  const minimap = shared["simplicial.minimap"] === true;
  const [sampleOverlay, setSampleOverlay] = useState(false); // View › Sample times
  // the window's dialogs (src/state/dialogs.ts): which is open, and what Settings, the search and Toolkits are open on
  const { state: pageState, dispatch } = usePage();
  const { about, runSettings: runDialog, picker, library, review, console: consoleOpen } = pageState.dialogs;
  const { settings, search, toolkits } = pageState.dialogs;
  // the workflow's dialogs (src/state/workflow.ts): the pickers, Open's asks, Unsaved, a typed folder, Make a package, Switch
  // app; most are drawn by WorkflowDialogs.tsx
  const workflow = useWorkflow();
  const { openTypes } = workflow;
  const { setFilePick, setAsk, setOpenTypes } = workflow;
  const open = (dialog: PageDialog) => dispatch({ type: "dialogs/open", dialog });
  const close = (dialog: PageDialog | "settings" | "search" | "toolkits") =>
    dispatch({ type: "dialogs/close", dialog });
  // the window's layout (src/state/layout.ts): the view mode, Navigator's page, the panels each mode hides; kept
  const { mode, page, hidden, setMode, setPage } = useLayout();
  const [shelf, setShelf] = useState<SubsystemCard[]>([]); // its Subsystems shelf, read each time it opens
  useEffect(() => {
    if (library) void listSubsystems().then((s) => setShelf(subsystemCards(s)));
  }, [library]);
  const [maskOf, setMaskOf] = useState<string | null>(null); // the group whose parameters (mask) are shown
  const stationView = useStationView(state); // 3D or Graph, and the floor grid
  const [runSettings, setRunSettings] = useState<RunSettings>({});
  const [booted, setBooted] = useState(WITHOUT); // the splash has handed over (at once without a station)
  const [retrying, setRetrying] = useState(false); // the first try found no station
  useEffect(() => {
    if (state.connection === "closed") setRetrying(true);
  }, [state.connection]);
  useEffect(() => {
    if (!GUEST && state.engine) remember(URL_);
  }, [state.engine]);
  // the run notch: Run › Run controls opens or closes it as its own Ctrl . does (hover, focus and its key open it too)
  const player = useRef<NotchHandle>(null);
  const [still, setStill] = useState(true); // nothing moves at start-up: the saved layout is simply there
  const conKey = useRef<HTMLButtonElement>(null);
  const flowBody = useRef<HTMLDivElement>(null);
  const pcol = useRef<HTMLDivElement>(null);
  const [splitHeight, setSplitHeight] = useState(0);
  const [splitHandleHeight, setSplitHandleHeight] = useState(0);
  const [boardHeadHeight, setBoardHeadHeight] = useState(36);
  const [boardHeight, setBoardHeight] = useState(
    () =>
      readStored(BOARD_HEIGHT_KEY, (v): v is number => typeof v === "number" && v >= BOARD_HEIGHT_MIN && v <= 4000) ??
      BOARD_HEIGHT,
  );
  const mouse = useRef<{ x: number; y: number } | null>(null);

  const running = state.run?.status === "running";
  // the workspace (a folder or a hub, the page's server's: hubs.ts), below; an example's (its URL, or its folder as the
  // server knows it: `example`) can't be edited or saved, only run (paperboat#75). Its banner offers Copy: the URL's
  // example, else the server's (PAPERBOAT_EXAMPLE, paperboat#85), so a window opened without ?example= has it too.
  const workspace = useWorkspace(); // workspace.ts
  const { ws, setWs, home: userHome, setHome: setUserHome, recent, setRecent, hubs, setHubs, opener } = workspace;
  const { loadRecent, hubOf, wsHub, closing: closingWs } = workspace;
  // The scratchpad's toolkits' WebAssembly plugins read the folder open here, read-only, and nothing else
  // (simplicial#412): it hears it once it says hello, and again whenever it changes.
  useEffect(() => {
    if (state.workspace && state.connection === "open") send({ type: "workspace", folder: ws?.root ?? null });
  }, [state.workspace, state.connection, ws?.root, send]);
  const example = !!EXAMPLE || !!ws?.example;
  const opened = EXAMPLE ?? (ws?.example?.id ? { id: ws.example.id, name: ws.example.name, to: undefined } : null);
  const editReason = editLock({ running, noStation: WITHOUT, example });
  // The Flow canvas: its blocks and wires (what a run sends), the level open on it, undo, and what its menus do.
  const [nodes, setNodes, onNodesChange] = useNodesState<FlowNode>([]);
  const [edges, setEdges, onEdgesChange] = useEdgesState<Wire>([]);
  const [level, setLevel] = useState<string | null>(null);
  const flow = useRef<FlowControls | null>(null);
  const { fitView, screenToFlowPosition } = useReactFlow();
  const fitFlow = useCallback(() => void fitView(FIT), [fitView]);

  // The Board: its instruments are the monitor blocks; its layout the flow's (in the project: arranging is a change,
  // Save writes it in the .psf), else the station's.
  const { monitors, taps, tap } = useBoardWiring(nodes, edges, setNodes, setEdges, log);
  const { layout, custom: saved, set: setBoard } = useBoardLayout(state.board);
  const [arranging, setArranging] = useState(false);

  // The workspace's file open in it, and the store every app shares.
  // A flow is a child of its station (format 1, project.ts): it opens on it, found by its path, else by name (E1–E9 below).
  const [original, setOriginal] = useState<StationFlow | null>(null);
  const [file, setFile] = useState<OpenedFile | null>(null);
  const launchFlow = useRef(false);
  // New flow: the canvas, with no file yet. A window opened on a running station by its address (?station=) starts on its
  // starter, as does an example's (?example=, which runs its starter); one the page started a station for (?start=: a package
  // switched to) or one with no address (the scratchpad's) shows the station page, as does any window once its flow is closed.
  const [untitled, setUntitled] = useState(
    !!OPENING.station && !OPENING.open && (!requested.start || !!EXAMPLE) && !WITHOUT,
  );
  // The station page shown over the flow that is open (the package opened again, Open .pst…): it ends when a flow is
  // picked, a page of the window is, or the flow changes
  const [stationPageOver, setStationPageOver] = useState(false);
  const [pending, setPending] = useState(!!OPENING.open || BARE); // ?open= (or, until the workspace says, an example's station) is on its way: no station page meanwhile
  // Manual Files reads and an accepted station switch are opening intervals outside page boot.
  const [openingFlow, setOpeningFlow] = useState(false);
  const openingFlowLeases = useRef(0);
  const beginOpeningFlow = () => {
    openingFlowLeases.current++;
    setOpeningFlow(true);
    let ended = false;
    return () => {
      if (ended) return;
      ended = true;
      openingFlowLeases.current = Math.max(0, openingFlowLeases.current - 1);
      if (!openingFlowLeases.current) setOpeningFlow(false);
    };
  };
  const duringOpeningFlow = async <T,>(work: () => Promise<T>): Promise<T> => {
    const finish = beginOpeningFlow();
    try {
      return await work();
    } finally {
      finish();
    }
  };
  const finding = useRef<{ doc: StationFlow | StationFlow0; at: OpenedFile } | null>(null); // what Find the station… is for
  useEffect(() => {
    getWorkspace().then(
      (r) => {
        setWs(r.workspace);
        setUserHome(r.home);
        // an example's window (`paperboat example open`: its folder, no station named): the example is a station folder, and
        // opens on it, as a window on a .psf opens on the flow's: its station running already, else started
        const at = r.workspace?.kind === "folder" && r.workspace.example ? r.workspace.root : "";
        if (BARE && at) void openExampleStation(at).then((ok) => ok || setPending(false));
        else if (BARE) setPending(false);
      },
      () => setPending(!!OPENING.open),
    );
    loadRecent();
    void listHubs().then(setHubs);
    loadExamples();
  }, []);
  // where Place a subsystem file… picks: the flow's hub, or its folder in the same picker
  const flowRoot = file ? rootOf(file) : undefined;
  const pickRoot =
    flowRoot &&
    (flowRoot.hub
      ? { root: flowRoot, hub: hubOf(flowRoot.hub) }
      : {
          root: flowRoot,
          hub: { id: "", name: baseName(flowRoot.folder!), place: "local" as const, path: flowRoot.folder! },
        });
  const fileName = file ? baseName(file.path) : "";
  // The window's station as found (its place, version, sha256; `at`: the hub or folder it is in) and the header the file gets.
  const [home, setHome] = useState<(Place & { at?: Root }) | null>(null);
  const [ref, setRef] = useState<StationRef>({ name: "" });
  const currentSharedStation = async (): Promise<Running | undefined> => {
    if (!GUEST || !state.engine || !PORT) return undefined;
    const listed = await runningStations();
    return listed
      ? listed.find((station) => station.port === PORT && station.engine === state.engine)
      : connectedSharedScratchpad(state.connection === "open", state.engine, URL_, APP_BASE);
  };
  // The open flow's changes that don't fit its station (E4, E9): kept in the file, shown nowhere, until removed.
  const [kept, setKept] = useState<Misfit[]>([]);
  const changes = useMemo(
    () => diff(state.starter, { station: state.station, variables: state.variables }),
    [state.starter, state.station, state.variables],
  );
  const changedVars = useMemo(() => new Set(Object.keys(changes.overrides.variables ?? {})), [changes]);
  const flowFile = (station = ref): StationFlow =>
    buildProject({
      station: { ...station, name: station.name || state.engine },
      flow: toFlow(nodes, edges, state.loaded?.flow),
      overrides: kept.reduce((o, m) => mergeOverrides(o, m.part), changes.overrides),
      variables: changes.own,
      board: saved,
      run: runSettings,
    });
  // The station whose browser copy of the Board layout the open flow took: it is removed when that flow is saved, not
  // before (another flow opened first leaves it be).
  const copyTaken = useRef("");
  /** Put a flow file in place on this station: its overrides applied to the starter (what doesn't fit kept apart), the
   *  canvas, the Board and the run settings. Without a station (?nostation), only what the file itself holds. A flow
   *  with no Board layout takes the one the browser kept for this station before layouts moved into the flow file, when
   *  it names one of the flow's monitors and the flow can be saved (`browserBoard`: the browser's, so the flow has a
   *  change to save; the copy goes when it is saved); `browser` false: not this one (Close file). A `board` the Board
   *  can't read opens the flow with the automatic layout, and says so. */
  const load = (
    doc: StationFlow | StationFlow0,
    at: OpenedFile | null,
    label = state.engine,
    browser = true,
  ): { misfits: Misfit[]; browserBoard: boolean } => {
    let misfits: Misfit[] = [];
    if (WITHOUT) {
      openFlow({
        flow: doc.flow,
        station: doc.paperboat === 0 ? (doc.station_objects ?? null) : null,
        variables: doc.variables ?? [],
      });
    } else {
      const o = onStarter(doc, state.starter, state.objects.length ? state.objects : null, label);
      openFlow({ flow: o.flow, station: o.station, variables: o.variables });
      misfits = o.misfits;
    }
    setKept(misfits);
    setRunSettings(doc.run ?? {});
    const board = openingLayout(
      doc.board,
      browser && !WITHOUT ? state.engine : "",
      monitorIdsOf(doc.flow, state.blocks),
      example,
    );
    copyTaken.current = board.fromBrowser ? state.engine : "";
    setBoard(board.layout);
    launchFlow.current = false;
    setFile(at);
    setOriginal(null);
    if (board.unreadable)
      notes.show(toast("simplicial.msg.board-unreadable", { name: at ? baseName(at.path) : "the flow" }));
    return { misfits, browserBoard: board.fromBrowser };
  };
  // Whether the project is saved, and unsaved work kept for a reload.
  // (its station by name only: where the station is found is not an edit; a move is marked changed on open, E2)
  const autoJoin = !!(GUEST && original && file?.hub && file.hub === ws?.hub && !example && !WITHOUT);
  const sharing = useLiveFlow({
    file,
    original,
    root: ws?.root,
    nodes,
    edges,
    setNodes,
    setEdges,
    blocks: state.blocks,
    connectors: state.connectors,
    locked: !!editReason,
    variables: state.variables,
    starter: state.starter.variables,
    setVariables: (variables) => send({ type: "variables.set", variables }),
    board: saved,
    setBoard,
    scratchpad: GUEST && home?.name === "scratchpad" && !home.path,
    settings: { overrides: { ...changes.overrides, variables: undefined }, runSettings },
  });
  const { live: liveFlow } = sharing;
  const lock = editReason || liveFlow?.lock || (autoJoin && !liveFlow ? "Joining the live flow" : "");
  useCanvasSync(state, nodes, edges, setNodes, setEdges, fitFlow, !!liveFlow);
  const localProject = useProject(
    state.engine,
    () => flowFile({ name: state.engine }),
    [nodes, edges, state.loaded, state.engine, changes, kept, saved, runSettings],
    file?.path ?? "Untitled",
    (s) => {
      load(
        s.expanded ? { ...s.project, flow: s.expanded } : s.project,
        s.name === "Untitled" ? null : { path: s.name },
      );
      // A shared page cannot look up host stations. Restore the draft's identity with its graph.
      setRef(s.project.paperboat === 1 ? s.project.station : { name: s.project.station });
      if (s.project.paperboat === 1)
        setOriginal(s.expanded ? s.project : { ...s.project, flow: collapseLinks(s.project.flow) });
      setUntitled(s.name === "Untitled");
    },
    original,
    {
      view: { nodes, edges, variables: state.variables },
      restore: (next) => {
        setNodes(next.nodes);
        setEdges(next.edges);
        if (next.variables !== state.variables) send({ type: "variables.set", variables: next.variables });
      },
      locked: !!lock,
      live: liveFlow ? sharing.history : null,
    },
    !!copyTaken.current,
  );
  const project = liveFlow ? { ...localProject, dirty: sharing.dirty } : localProject;
  // Wait for this file’s initial projection before attaching the connector.
  // Never publish the previous canvas or an unresolved local recovery as a new edit.
  useEffect(() => {
    if (autoJoin && !liveFlow && !editReason && localProject.canJoin()) sharing.join();
  });
  const { history } = project;
  /** The flow is saved: the browser's old Board layout it took, if any, has found its home. */
  const savedProject = () => {
    const clean = project.saved();
    if (copyTaken.current) dropBrowserLayout(copyTaken.current);
    copyTaken.current = "";
    return clean;
  };
  /** A failure as a toast: the catalogue's message (its `{error}`: what failed said), Learn more on its page. */
  const failed = (id: MessageId, err: unknown, params: Values = {}) => notes.show(failure(id, err, params));
  // the window on another station, or on its flow without one (stationSwitch.ts)
  const { switchTo, openExampleStation, without } = stationSwitch(failed, beginOpeningFlow);
  // the examples, and opening one: one of a package you don't have offered first, with the package to install
  const { examples, loadExamples, offer, closeOffer, offerExample, openAnExample, exampleOfferAdapter, offerKey } =
    useExampleOffer(example ? opened?.to : ws?.root, notes, failed);
  // an example's banner's Copy, and a save refused in its window (exampleCopy.ts)
  const { copyTo, copyExampleTo, refuse } = useExampleCopy({ opened, wsName: ws?.name, home: userHome, notes, failed });
  /** Before the open flow is replaced or closed: Save, Don't save, Cancel, when it has changes (unsaved.tsx). */
  // Only a flow that is open: on the station page (Ctrl W closed it) the starter behind it is no one's work, even if it changed as
  // it settled on a slow machine (#418)
  const { guard, settled, dirty } = useGuard(project.dirty && (!!file || untitled));
  // A note's key (E2's Save, E3's Review), wired here; Save through a ref: the note outlives the render that made it.
  const saveNow = useRef<() => void>(() => {});
  const shown = ({ act, state, ...n }: Note): Omit<Toast, "id"> => ({
    ...news(n),
    ...(state ? { state } : {}),
    ...(act === "save"
      ? { actions: [{ label: "Save", run: () => saveNow.current() }] }
      : act === "review"
        ? { actions: [{ label: "Review", primary: true, run: () => open("review") }] }
        : {}),
  });
  // The flow file the station was started with (`paperboat open f.psf`, psf.load; #261), opened on its starter as File ›
  // Open opens one: its overrides applied, what doesn't fit kept. The page doesn't know where it is: Save asks where.
  // Once per page (servedFlow.ts). Another file asks first when there are changes (guard), as File › Open does.
  useServedFlow(state.served, (served) => {
    const name = served.name ?? "the flow";
    guard(() => {
      const { misfits, browserBoard } = load(served.psf, null);
      launchFlow.current = true;
      project.opened(browserBoard);
      const v = versionNote(name, stationOf(served.psf), { name: state.engine }, misfits);
      notes.show(
        v
          ? shown(v)
          : toast(served.psf.paperboat === 0 ? "simplicial.msg.flow-opened-old" : "simplicial.msg.flow-opened", {
              name,
            }),
      );
    });
  });
  // The window's station, found once it says hello (by name; in the hub or folder it was started from, if any): its version for the file.
  useEffect(() => {
    if (!state.engine) return;
    const at = rootOf(OPENING.start);
    if (GUEST) {
      void currentSharedStation().then((running) => {
        if (!running) return;
        const place = placeFromRunning(running);
        setHome((h) => h ?? { ...place, ...(at && running.path ? { at } : {}) });
        setRef((r) => (r.name ? r : refOf(place)));
      });
      return;
    }
    findStation(at && OPENING.start?.path ? { ...at, path: OPENING.start.path } : { ...at, name: state.engine }).then(
      (f) => {
        if (!("found" in f)) return;
        setHome(
          (h) =>
            h ?? { ...f.found, ...(at && (f.found.where === "path" || f.found.where === "workspace") ? { at } : {}) },
        );
        setRef((r) => (r.name ? r : refOf(f.found)));
      },
      () => {},
    );
  }, [state.engine]); // eslint-disable-line react-hooks/exhaustive-deps -- current route and station are fixed for the page

  /** Open a flow file read from `at`: on this window's station when it is the flow's (`use`: whatever it names), else after
   *  a word: Can't find it (E1), or Open it on its station (E5); `auto` (the window opened on the file, ?open=): its
   *  station starts, no word; `started` (the window a switch started it in, ?start=): a station that still calls itself
   *  another name is offered as it is, never started again (#263). */
  const takeLoaded = async (
    doc: StationFlow | StationFlow0,
    at: OpenedFile,
    use = false,
    auto = false,
    started = false,
    usePlace?: Place,
  ) => {
    const disk = doc;
    const reference = stationOf(doc);
    const made = GUEST ? sharedStation(reference) : reference;
    const name = baseName(at.path);
    const root = rootOf(at);
    if (root) doc = { ...doc, flow: await openLinks(doc.flow, root, at.path) };
    if (WITHOUT) return void (load(doc, at), notes.show(toast("simplicial.msg.flow-without-station", { name })));
    let mine = false;
    let f: Finding | null = null;
    let active: Running | undefined;
    let target: Place | undefined;
    if (GUEST) {
      try {
        const running = await runningStations();
        active = running
          ? running.find((station) => station.port === PORT && station.engine === state.engine)
          : connectedSharedScratchpad(state.connection === "open", state.engine, URL_, APP_BASE);
        if (!active) return void cantFind(doc, at, null);
        if (use) {
          mine = true;
          f = { found: placeFromRunning(active) };
        } else {
          if (made.name === "scratchpad") {
            const scratchpad = running
              ? running.find((station) => sameRunningStation(station, made))
              : sameRunningStation(active, made)
                ? active
                : undefined;
            if (scratchpad) target = placeFromRunning(scratchpad);
          } else if (root?.hub) {
            const path = made.path === undefined ? undefined : besidePath(at.path, made.path);
            const found = sharedPackage(made, path || undefined, await listHub(root), true);
            if (found && "found" in found) {
              const station = running?.find((item) => sameRunningStation(item, found.found));
              target = { ...found.found, ...(station ? { port: station.port } : {}) };
            }
          }
          const foundTarget = target;
          const exact = foundTarget
            ? running
              ? running.find((station) => sameRunningStation(station, foundTarget))
              : sameRunningStation(active, foundTarget)
                ? active
                : undefined
            : undefined;
          mine = !!exact && exact.port === active.port;
          f = target ? { found: { ...target, ...(exact ? { port: exact.port } : {}) } } : null;
        }
      } catch {
        /* A shared package is usable only when the active station list and current hub listing agree. */
        f = null;
        mine = false;
      }
    } else
      try {
        // A station of a hub or folder is the one this window runs only by its port (a .pst's own path and digest);
        // one found by name, installed or running, by that name: there may be several of the scratchpad.
        const here = (place: Place) =>
          place.port === PORT ||
          ((place.where === "installed" || place.where === "running") && place.name === state.engine);
        if (use) {
          mine = true;
          const current = usePlace ?? (home?.port === PORT ? home : undefined);
          if (current) f = { found: current };
          else {
            const starting = rootOf(OPENING.start);
            const exact = await findStation(
              starting && OPENING.start?.path
                ? { ...starting, path: OPENING.start.path }
                : { name: state.engine, version: ref.version },
            );
            f = "found" in exact && here(exact.found) ? exact : null; // never another station's place
          }
        } else {
          f = await findStation(root ? { ...root, path: at.path } : { name: made.name, version: made.version });
          mine = "found" in f && here(f.found);
        }
      } catch {
        /* The desktop path must resolve the exact running station before taking this flow. */
      }
    if (!mine) {
      if (!f || !("found" in f)) {
        if (made.name === "scratchpad" && (await scratchpadTaken()))
          return project.tell(otherScratchpadNotice(name, SCRATCHPAD_PORT, () => without(at)));
        return cantFind(doc, at, f);
      }
      const startedHere =
        GUEST &&
        !!target &&
        !!active?.path &&
        target.path === active.path &&
        !!requested.start &&
        requested.start.hub === root?.hub &&
        requested.start.path === active.path;
      const way = otherWay({ auto, started: started || startedHere });
      if (way === "started") return startedOther(doc, at);
      return way === "switch" ? guard(() => void switchTo(f.found, at)) : otherStation(at, f.found);
    }
    const place = f && "found" in f ? f.found : null;
    guard(() => {
      const { misfits, browserBoard } = load(doc, at, place ? named(place) : state.engine);
      if (disk.paperboat === 1 && root && !WITHOUT) setOriginal(disk);
      if (GUEST && made.name === state.engine && !made.path && !made.version && !made.sha256) setRef(made);
      const inThis = place && root && (place.where === "path" || place.where === "workspace");
      if (place) {
        setHome({ ...place, ...(inThis ? { at: root } : {}) });
        setRef(refOf(place, inThis ? relPath(at.path, place.path) : undefined));
      }
      setUntitled(false);
      const moved = place ? movedNote(stem(at.path), made, place) : null;
      project.opened(browserBoard || openedChanged({ use, made, place, engine: state.engine }));
      const v = place && versionNote(stem(at.path), made, place, misfits);
      if (moved || !v)
        notes.show(
          moved
            ? shown(moved)
            : toast(doc.paperboat === 0 ? "simplicial.msg.flow-opened-old" : "simplicial.msg.flow-opened", { name }),
        );
      if (v) notes.show(shown(v)); // E3 says it opened, and what to look at
    });
  };
  const take = (
    doc: StationFlow | StationFlow0,
    at: OpenedFile,
    use = false,
    auto = false,
    started = false,
    usePlace?: Place,
  ) => duringOpeningFlow(() => takeLoaded(doc, at, use, auto, started, usePlace));
  // E1: no station found anywhere it looked.
  const cantFind = (doc: StationFlow | StationFlow0, at: OpenedFile, f: Finding | null) => {
    const made = stationOf(doc),
      name = baseName(at.path);
    project.tell(
      cantFindNotice(made, name, f && "missing" in f ? lookedList(f, ws?.name) : undefined, {
        find: at.hub
          ? () => {
              finding.current = { doc, at };
              setFilePick("find");
            }
          : undefined,
        without: () => without(at),
      }),
    );
  };
  // E5: the flow's station isn't this window's.
  const otherStation = (at: OpenedFile, place: Place) => {
    project.tell(
      otherStationNotice(stem(at.path), state.engine, place.name, {
        switch: () => guard(() => void switchTo(place, at)),
        newWindow: () => void switchTo(place, at, { tab: window.open("", "_blank") }),
      }),
    );
  };
  // #263: the station this window started for the flow calls itself another name than the flow's.
  const startedOther = (doc: StationFlow | StationFlow0, at: OpenedFile) => {
    project.tell(startedOtherNotice(stem(at.path), stationOf(doc).name, state.engine, () => void take(doc, at, true)));
  };
  /** Find the station… (E1's): a .pst picked in the hub; another station's name asks first, then the flow opens on it. */
  const foundIt = async (root: Root, path: string) => {
    setFilePick(null);
    const it = finding.current;
    const st = (await listHub(root).catch(() => [])).find((row) => row.kind === "file" && row.path === path)?.station;
    if (!it || !st?.name || !st.sha256 || !/^[a-f\d]{64}$/i.test(st.sha256))
      return void notes.show(toast("simplicial.msg.station-unreadable", { path }));
    const active = GUEST ? await currentSharedStation() : undefined;
    let activePackage: Place | undefined;
    if (!GUEST) {
      try {
        const found = await findStation({ ...root, path });
        if ("found" in found && found.found.path === path && found.found.port === PORT) activePackage = found.found;
      } catch {
        /* An unreadable or no longer active package cannot be the window's current station. */
      }
    }
    const currentMatches = GUEST
      ? sameRunningStation(active, { name: st.name, path, version: st.version, sha256: st.sha256 })
      : !!activePackage &&
        activePackage.name === st.name &&
        activePackage.version === st.version &&
        activePackage.sha256?.toLowerCase() === st.sha256.toLowerCase();
    const go = () =>
      currentMatches
        ? void take(it.doc, it.at, true, false, false, activePackage)
        : void switchTo({ ...root, path }, it.at, { use: true, sha256: st.sha256 });
    const made = GUEST ? sharedStation(stationOf(it.doc)) : stationOf(it.doc);
    const referenceMatches =
      st.name === made.name &&
      (made.path === undefined || besidePath(it.at.path, made.path) === path) &&
      made.version === st.version &&
      made.sha256 === st.sha256;
    if (referenceMatches) return go();
    project.tell(notThisNotice(stem(it.at.path), st, made, go));
  };

  /** The station's starter again, no file; `browser`: it may take the browser's old Board layout (New flow, not Close). */
  const fresh = (browser: boolean) => {
    const { browserBoard } = load(
      buildProject({ station: ref, flow: state.starter.graph ?? { nodes: [], edges: [] } }),
      null,
      state.engine,
      browser,
    );
    setRef((r) => refOf({ ...r, name: r.name || state.engine }));
    project.opened(browserBoard);
  };
  /** File › New flow: the station's starter, unsaved until Save asks where. Close file: back to the station page. */
  const newProject = () =>
    guard(() => {
      fresh(true);
      setUntitled(true);
      setStationPageOver(false);
    });
  const closeFile = () =>
    guard(() => {
      fresh(false);
      setUntitled(false);
      setStationPageOver(false);
    });
  /** Work somewhere else (a folder, a hub, nothing): the open flow closes first (unsaved work asks), then the station page.
   *  `what`: the folder or hub on its way: the page, the well and Connect to a hub say so until it is open. */
  const switchWs = (
    to: Parameters<typeof setWorkspace>[0],
    said?: (w: Workspace | null) => string,
    then?: () => void,
    what?: Omit<Opening, "error" | "detail">,
  ) =>
    guard(() => {
      const work = () =>
        setWorkspace(to).then((r) => {
          setWs(r.workspace);
          loadRecent();
          fresh(false);
          setUntitled(false);
          if (said) notes.show(toast("simplicial.msg.workspace-changed", { name: said(r.workspace) }));
          then?.();
        });
      void (what ? opener.open(what, work) : work()).catch((e) => failed("simplicial.msg.workspace-not-changed", e));
    }, closingWs);
  const workInFolder = (path: string) =>
    switchWs({ folder: path }, (w) => w?.name ?? baseName(path), undefined, { name: baseName(path), path });
  const connect = (id: string, thenOpen = false) =>
    switchWs({ hub: id }, (w) => w?.name ?? id, thenOpen ? () => setFilePick("open") : undefined, {
      name: hubs.find((h) => h.id === id)?.name ?? id,
      hub: id,
    });
  const closeWorkspace = () => switchWs({});
  /** Open folder…: the system's dialog in a Paperboat window, else the path typed. */
  const openFolder = async () => {
    const sh = shell();
    if (!sh) return setAsk("folder");
    const p = await sh.pickFolder("Open folder");
    if (p) workInFolder(p);
  };
  const newHub = () => notes.show(toast("simplicial.msg.hubs-in-malachite"));
  const askConnect = async (thenOpen = false) => {
    setHubs(await listHubs());
    setAsk(thenOpen ? "connect-open" : "connect");
  };
  /** Open file…: in a hub, our picker over it; outside one, a local file or a hub (Malachite installed), else a local file. */
  const openFile = async (types: readonly string[] = TYPES) => {
    setOpenTypes(types);
    const known = await listHubs();
    setHubs(known);
    if (ws?.kind === "hub") return setFilePick("open");
    if (known.length) return setAsk("open");
    void openLocal(types);
  };
  const openLocal = async (types = openTypes) => {
    const sh = shell();
    if (!sh) return setAsk("file");
    const p = await sh.pickFile([...types], types.includes("psf") ? "Open a flow or a station" : "Open a station");
    if (p) openPath(p);
  };
  /** A file on this computer (its absolute path): its folder, or the hub that holds it, becomes the workspace, then it opens. */
  const openPath = (path: string) =>
    guard(
      () =>
        void (async () => {
          try {
            const r = await setWorkspace({ file: path });
            setWs(r.workspace);
            loadRecent();
            const root = rootOf(r.workspace);
            if (!root || !r.path) throw new Error("not in a folder");
            await openIn(root, r.path);
          } catch (e) {
            failed("simplicial.msg.not-opened", e, { name: baseName(path) });
          }
        })(),
      path.startsWith(`${ws?.root ?? "\0"}/`) ? undefined : closingWs,
    );
  /** Picking a .pst opens its station and shows its page (the window already on it: the page comes over the open flow); a .psf opens on its station. */
  const openIn = async (root: Root, path: string) => {
    setFilePick(null);
    if (path.endsWith(".pst")) {
      close("picker"); // Choose a station…'s Open .pst… leaves its dialog under the picker
      if (!state.engine) return void switchTo({ ...root, path }, null); // no station yet (Choose a station's Open .pst…): straight to it
      const st = (await listHub(root).catch(() => [])).find((row) => row.kind === "file" && row.path === path)?.station;
      if (!st?.name || !st.sha256 || !/^[a-f\d]{64}$/i.test(st.sha256)) {
        notes.show(toast("simplicial.msg.station-unreadable", { path }));
        return;
      }
      let alreadyHere = false;
      if (GUEST) {
        alreadyHere = sameRunningStation(await currentSharedStation(), {
          name: st?.name ?? "",
          path,
          version: st?.version,
          sha256: st?.sha256,
        });
      } else {
        try {
          const current = await findStation({ ...root, path });
          alreadyHere =
            "found" in current &&
            current.found.path === path &&
            current.found.port === PORT &&
            current.found.name === st.name &&
            current.found.version === st.version &&
            current.found.sha256?.toLowerCase() === st.sha256.toLowerCase();
        } catch {
          /* A same-named host is not proof that this package is running. */
        }
      }
      if (alreadyHere) return void (file || untitled ? setStationPageOver(true) : undefined); // its page is the window's already, or comes over the flow
      return project.tell(
        openStationNotice(st, baseName(path), state.engine, {
          switch: () => guard(() => void switchTo({ ...root, path }, null, { sha256: st?.sha256 })),
          newWindow: () =>
            void switchTo({ ...root, path }, null, { tab: window.open("", "_blank"), sha256: st?.sha256 }),
        }),
      );
    }
    try {
      await duringOpeningFlow(async () => take(await readFlow(root, path), { ...root, path }));
    } catch (e) {
      failed("simplicial.msg.not-opened", e, { name: path });
    }
  };
  /** File › Open recent and the station page's Recent: a folder, a hub, or a file (its folder or hub comes with it). */
  const openRecent = (e: RecentEntry) =>
    e.kind === "folder" ? workInFolder(e.path) : e.kind === "hub" && e.hub ? connect(e.hub) : openPath(e.path);
  const recentItems = recentMenu(
    recentFor({ version: 1, recent }, "simplicial", { hubs: hubs.length > 0 }),
    openRecent,
    () =>
      void clearRecent().then(
        (r) => setRecent(r.recent ?? []),
        (e) => failed("simplicial.msg.recent-not-cleared", e),
      ),
  );
  /** Save as… in a browser: a download, named after the file; its station by name only (no path). */
  const download = () => {
    const a = document.createElement("a");
    const { path: _path, ...station } = ref;
    const psf = downloadable(flowFile(station));
    try {
      if (!liveFlow && !WITHOUT) checkSaveBindings(psf, bindable(state.starter.variables, live));
    } catch (e) {
      return failed("simplicial.msg.not-saved", e, { name: saveName(file, state.engine) });
    }
    a.href = URL.createObjectURL(new Blob([JSON.stringify(psf, null, 2)], { type: "application/json" }));
    a.download = saveName(file, state.engine);
    a.click();
    window.setTimeout(() => URL.revokeObjectURL(a.href), 1000);
    setFile({ path: a.download });
    setRef(station);
    savedProject();
  };
  /** Save as…: in a hub, our picker; else the system's dialog (its folder, or the hub that holds it, becomes the workspace), else a download. */
  const saveFileAs = async () => {
    if (example) return refuse();
    if (ws?.kind === "hub") return setFilePick("save");
    const sh = shell();
    if (!sh) return download();
    const p = await sh.pickSave(saveName(file, state.engine), ["psf"], "Save the flow as");
    if (!p) return;
    try {
      const r = await setWorkspace({ file: p });
      setWs(r.workspace);
      const root = rootOf(r.workspace);
      if (!root || !r.path) throw new Error("not in a folder");
      await saveIn(root, r.path);
    } catch (e) {
      failed("simplicial.msg.not-saved", e, { name: baseName(p) });
    }
  };
  /** Write the flow to `path` in a hub or folder: its station's path from there (that place's station of its name), else by name (E8). */
  const sharedPlaceIn = async (root: Root): Promise<Place> => {
    const running = await currentSharedStation();
    if (!running || !root.hub)
      throw new Error(
        "This station is no longer connected to the hub. Choose a station from the hub's station picker.",
      );
    if (running.engine === "scratchpad" && !running.path) return placeFromRunning(running);
    if (!running.path || !running.sha256)
      throw new Error("This station has no .pst path and digest. Choose its package again from Files.");
    const found = sharedPackage(
      {
        name: running.engine,
        ...(running.version !== undefined ? { version: running.version } : {}),
        sha256: running.sha256,
        path: running.path,
      },
      running.path,
      await listHub(root),
    );
    if (!found || !("found" in found))
      throw new Error("This station's .pst is no longer visible in the hub. Open the current package from Files.");
    return { ...found.found, port: running.port };
  };
  const writeIn = async (root: Root, path: string): Promise<Note | null | false> => {
    if (example) throw new Error(READ_ONLY);
    if (liveFlow && root.hub === file?.hub && path === file?.path) {
      if (GUEST && !WITHOUT) {
        const place = await sharedPlaceIn(root);
        const station =
          place.name === "scratchpad"
            ? ({ name: "scratchpad" } as const)
            : place.path
              ? refOf(place, relPath(path, place.path))
              : (() => {
                  throw new Error("This station has no visible .pst package in the hub. Open a package from Files.");
                })();
        const next = original && !sameStationReference(original.station, place, path) ? station : undefined;
        await sharing.save(next);
        if (next && original) {
          setOriginal({ ...original, station: next });
          setRef(next);
        }
      } else await sharing.save();
      return null;
    }
    const ticket = project.beginSave();
    let uncertain = false;
    try {
      let f: Finding | null = null;
      let place: Place | null = null;
      if (GUEST && !WITHOUT) place = await sharedPlaceIn(root);
      else {
        const sameFile = root.hub === file?.hub && root.folder === file?.folder && path === file?.path;
        try {
          f = await findStation(sameFile ? { ...root, path } : { ...root, name: state.engine, version: ref.version });
        } catch {
          /* by name */
        }
        place =
          f && "found" in f && (f.found.where === "path" || f.found.where === "workspace") && f.found.port === PORT
            ? f.found
            : null;
      }
      if (!ticket.current()) return false;
      const before =
        original && root.hub === file?.hub && root.folder === file?.folder && path === file?.path
          ? original
          : undefined;
      const unchanged =
        before && !project.changed && place && sameStationReference(before.station, place, path)
          ? before.station
          : undefined;
      const keepReference = () => {
        if (before) return before.station;
        if (!ref.path) return ref;
        const sourceRoot = rootOf(file) ?? home?.at;
        const sourceStation =
          file && sourceRoot && JSON.stringify(sourceRoot) === JSON.stringify(root)
            ? besidePath(file.path, ref.path)
            : home?.at && JSON.stringify(home.at) === JSON.stringify(root)
              ? home.path
              : "";
        // another place: by name, as E8 says (the station stays where it is)
        return sourceStation ? { ...ref, path: relPath(path, sourceStation) } : writtenRef(ref, null, path);
      };
      const station = GUEST
        ? WITHOUT
          ? (unchanged ?? ref)
          : unchanged
            ? sharedStation(unchanged)
            : place?.name === "scratchpad"
              ? { name: "scratchpad" }
              : place?.path
                ? refOf(place, relPath(path, place.path))
                : (() => {
                    throw new Error("This station has no visible .pst package in the hub. Open a package from Files.");
                  })()
        : (unchanged ?? (place ? writtenRef(ref, place, path) : keepReference()));
      const psf = { ...project.view, station };
      let outgoing: StationFlow;
      if (liveFlow) outgoing = liveFlow.copy(psf);
      else {
        outgoing = { ...project.document(), station };
        if (!WITHOUT) checkSaveBindings(outgoing, bindable(state.starter.variables, live), psf.flow);
      }
      if (project.copyOnly && listedAt(root, path))
        throw new Error("This draft may be missing file details. Save a copy under a new name.");
      await writeFlow(root, path, outgoing, before, project.copyOnly);
      if (!ticket.current()) return false;
      setOriginal(outgoing);
      setRef(station);
      setFile({ ...root, path });
      setUntitled(false);
      const clean = savedProject();
      loadRecent();
      if (place) setHome({ ...place, at: root });
      if (!clean) return false;
      const nameOf = (r: Root) => (r.hub ? hubOf(r.hub).name : baseName(r.folder!));
      const apart = apartFrom(home, place, root);
      return apart ? apartNote(stem(path), state.engine, nameOf(apart), nameOf(root)) : null;
    } catch (error) {
      if (!ticket.current()) return false;
      uncertain = error instanceof UnconfirmedWrite;
      throw error;
    } finally {
      ticket.finish(uncertain);
    }
  };
  const saveIn = async (root: Root, path: string) => {
    setFilePick(null);
    try {
      const apart = await writeIn(root, path);
      if (apart === false) return;
      notes.show(apart ? shown(apart) : toast("simplicial.msg.saved", { name: baseName(path) }));
    } catch (e) {
      failed("simplicial.msg.not-saved", e, { name: baseName(path) });
    }
  };
  /** Save: back where it came from; a new flow, or a download, asks where (Save as…). */
  const saveFile = () => {
    if (example) return refuse();
    const root = rootOf(file);
    if (!root || !file) return void saveFileAs();
    void saveIn(root, file.path);
  };
  saveNow.current = saveFile;
  // ?open=: the flow the address asks for, once the station has said hello, or without one (openOnStart.ts)
  useOpenOnStart(
    OPENING,
    { booted, engine: state.engine, starter: state.starter.graph },
    { setWs, take, switchTo, done: () => setPending(false), failed },
  );
  // A shared page has one hub. Keep the opened flow addressable across reloads
  // and app switches, without carrying a transient station port in the URL.
  useEffect(() => {
    if (!GUEST || pending || WITHOUT) return;
    const url = new URL(location.href);
    if (file?.path) url.searchParams.set("open", file.path);
    else url.searchParams.delete("open");
    url.searchParams.delete("station");
    if (url.searchParams.has("start") && state.engine) url.searchParams.delete("start");
    if (url.href !== location.href) window.history.replaceState(window.history.state, "", url);
  }, [file?.path, pending, state.engine]);
  // E6: while the window waits for its station, what the station's start says: failed, and why; installing
  const start = useStationStart(PORT, !booted && !WITHOUT && !!PORT);
  const { failed: startFailed, installing } = start;
  const showLog = () => {
    open("console");
    if (PORT)
      void stationLog(PORT).then(
        (text) => {
          for (const line of text.split("\n").filter(Boolean).slice(-200)) log("info", line);
        },
        () => {},
      );
  };
  // the last run's marks on the canvas: each block's state in it, and the blocks drawn lit (a lit Lamp)
  const { runStates, on: onBlocks } = useRunMarks(state);

  useEffect(() => {
    if (!booted) return;
    const f = requestAnimationFrame(() => requestAnimationFrame(() => setStill(false)));
    return () => cancelAnimationFrame(f);
  }, [booted]);
  useEffect(() => {
    const node = pcol.current;
    if (!node) return;
    const split = node.querySelector<HTMLElement>(".commander-board-split");
    const handle = split?.querySelector<HTMLElement>(".split-handle");
    const measure = () => {
      const zoom = pageZoom();
      setSplitHeight((split ?? node).getBoundingClientRect().height / zoom);
      setSplitHandleHeight(handle ? handle.getBoundingClientRect().height / zoom : 0);
      const head = node.querySelector<HTMLElement>(".pg-board > .panel > .panel-head");
      if (head) {
        const height = head.getBoundingClientRect().height / zoom;
        if (height) setBoardHeadHeight(height);
      }
    };
    const observer = new ResizeObserver(measure);
    observer.observe(node);
    if (split) observer.observe(split);
    if (handle) observer.observe(handle);
    measure();
    return () => observer.disconnect();
  }, [booted]);
  const projectName = file ? stem(file.path) : state.engine;
  useEffect(() => {
    document.title = projectName ? `${project.dirty ? "● " : ""}${projectName} · Simplicial` : "Simplicial";
  }, [projectName, project.dirty]);

  const station = state.stationView.visible !== false;
  const shownPage: Page = !station && page === "station" ? "flow" : page;
  const pages = station ? PAGES : PAGES.filter((p) => p !== "station");
  const hid = (p: Pane) => hidden[mode].includes(p);
  // the panels as laid out: those the window has no room for folded, one opened again lying over the pages; every
  // show or hide of a side panel goes through it (Lookout's drawers, the Variables; the Board's drawer passes through)
  // the side panels are sized by dragging their inner edge (the kit's Panel `onWidth`): their widths are kept in the
  // browser, held to the window, and the fit counts them
  const [varsW, setVarsW] = usePanelWidth("simplicial.variables", VARS_W, { mainMin: PAGES_MIN });
  const [stationW, setStationW] = usePanelWidth("simplicial.station", LOOK_W.st ?? 380, { mainMin: PAGES_MIN });
  const [flowW, setFlowW] = usePanelWidth("simplicial.flow", LOOK_W.fl ?? 480, { mainMin: PAGES_MIN });
  const fit = usePanelFit({
    hidden: Object.fromEntries(PANES[mode].map((p) => [p, hid(p)])),
    onHidden: (next) => dispatch({ type: "layout/panels", hidden: next }),
    ...rowOf(mode, station, { st: stationW, fl: flowW, r: varsW }),
  });
  const shut = (p: Pane) => !!fit.hidden[p];
  const boardHeightMax = splitHeight ? Math.floor(splitHeight * 0.6) : BOARD_HEIGHT;
  const boardSplitOtherMin = BOARD_PAGES_MIN + splitHandleHeight;
  const boardSize = Math.min(
    boardHeight,
    splitHeight
      ? maxSize({ min: BOARD_HEIGHT_MIN, max: boardHeightMax, otherMin: boardSplitOtherMin, total: splitHeight })
      : BOARD_HEIGHT,
  );
  const boardSplitSize = shut("bd") ? boardHeadHeight : boardSize;
  const keepBoardHeight = (height: number) => {
    setBoardHeight(height);
    writeStored(BOARD_HEIGHT_KEY, height);
  };
  // Focus mode (Ctrl Shift F, View › Focus mode; paperboat-ui#67): every drawer of every view mode collapses (the
  // Variables, Navigator's; Commander's Board drawer; Lookout's Station and Flow drawers), so a mode switched to is
  // focused too; the same key opens them again as they were. The rail and the bar stay.
  const focusMode = useFocusMode({
    hidden: drawersOf(hidden, station),
    remember: "simplicial.focus",
    onHidden: (next) => dispatch({ type: "layout/drawers", hidden: next }),
  });
  const go = (p: Page) => {
    setStationPageOver(false); // a page of the window, the Flow too, leaves the station page that came over it
    dispatch({ type: "layout/go", page: p, station });
  };

  const inLinked = linkedLock(level, nodes);
  const whyNot = whyNoRun({ running, opening: pending || openingFlow, connected: state.connection === "open", nodes });
  /** Arrange the Board, in view: its page in Navigator, its drawer open in Commander. */
  const arrangeBoard = () => {
    if (!arranging && mode === "navigator") setPage("board");
    if (!arranging && mode === "commander" && hid("bd")) fit.toggle("bd", false);
    setArranging((a) => !a);
  };
  const run = () => {
    if (whyNot || openingFlowLeases.current > 0) return;
    setStationPageOver(false); // a run is watched on the flow, not behind the station page
    if (mode === "commander" && hid("bd")) fit.toggle("bd", false); // a run is watched on the Board
    send({
      type: "graph.run",
      flow_file:
        file && pickRoot?.hub.path ? `${pickRoot.hub.path}/${file.path}` : !file && launchFlow.current ? undefined : "",
      graph: resolveMasks(toGraph(nodes, edges, state.loaded?.flow)),
      ...(state.station ? { station: state.station } : {}),
      ...(Object.keys(runSettings).length ? { settings: runSettings } : {}),
      variables: state.variables,
    });
  };
  // Julix's live variables: a param can be bound to the flow's variables, then the live ones they don't hide (the
  // station resolves them so)
  const live = useMemo(
    () => liveOf(state.remoteVariables, state.pageVariables),
    [state.remoteVariables, state.pageVariables],
  );
  // what a .pss on the canvas needs and you haven't: the notices at the top of the bay (fileNeeds.tsx)
  const { check: checkFile, notices: needsNotices } = useFileNeeds({
    toolkits: state.toolkits,
    blocks: state.blocks,
    restart: restartStation,
    log,
    showConsole: () => open("console"),
    failed,
  });
  // the subsystem files the Flow holds by link: saved, read, placed, located (flow/subsystemFiles.tsx)
  const {
    savePss,
    openLinks,
    placePss,
    placeCopy,
    locate,
    element: subsystemPicker,
  } = useSubsystemFiles({
    state,
    file,
    nodes,
    edges,
    setNodes,
    setEdges,
    level,
    live,
    screenToFlowPosition,
    pickRoot,
    checkFile,
    notes,
    failed,
  });
  const cancel = () => send({ type: "run.cancel" });
  /** The next run's settings (the run notch's, Run settings…): a new speed reaches the run in progress at once. */
  const setRun = (next: RunSettings) => {
    const speed = (s: RunSettings) => s.speed ?? state.runDefaults.speed ?? 0;
    if (running && speed(next) !== speed(runSettings)) send({ type: "run.speed", speed: speed(next) });
    setRunSettings(next);
  };
  const errors = state.logs.filter((l) => l.level === "error").length;

  // the hub's files (the well's Files key: the kit's flyout over the bay) and its other apps (Switch app…, Alt A),
  // paperboat-ui#129: hubFiles.tsx
  const hub = ws?.hub;
  const sharedView = useSharedHub(GUEST ? "simplicial" : undefined, file?.path ?? null);
  const people = useHubPresence({ hub, flow: hub && file?.hub === hub ? file.path : null });
  const filePeople = useMemo(() => filePeopleMap(people), [people]);
  const {
    fly,
    showFiles,
    openHubFile,
    openSwitcher,
    chosenFiles,
    makeFrom,
    appLabels,
    flyout,
    previewWindow,
    switcherDialog,
  } = useHubFiles({
    sharedView,
    people: sharedView?.files ?? filePeople,
    ws,
    recent,
    shared,
    guard,
    settled,
    openIn,
    example,
    active: file?.path,
    notes,
    failed,
  });

  const picked = nodes.some((n) => n.selected && !(isBlock(n) && n.data.def.linked));
  // The station page shows while the window has a station and no flow in front, or comes over the open flow
  // (stationPageOver); the File menu's "a file is open" is about the flow, not the page.
  const noFlow = booted && !WITHOUT && !pending && !file && !untitled;
  const showStart = noFlow || (stationPageOver && booted && !WITHOUT && !pending);
  // what the page lists: the open folder or hub as the server lists it, read whenever the page shows (null: none is open;
  // undefined: being read), and what changes it (an import)
  const pageRoot = rootOf(ws);
  const [flowRows, setFlowRows] = useState<HubEntry[] | null | undefined>(null);
  const [flowsRead, readFlowsAgain] = useReducer((n: number) => n + 1, 0);
  useEffect(() => {
    if (!pageRoot) return void setFlowRows(null);
    if (!showStart) return;
    let live = true;
    setFlowRows((rows) => rows ?? undefined);
    void listHub(pageRoot).then(
      (rows) => live && setFlowRows(rows),
      () => live && setFlowRows([]),
    );
    return () => {
      live = false;
    };
  }, [showStart, ws?.hub, ws?.root, state.engine, flowsRead]); // eslint-disable-line react-hooks/exhaustive-deps -- pageRoot is ws's
  // the page over a flow ends with that flow: another is open, or the window goes to its Save as
  useEffect(() => setStationPageOver(false), [file?.path, untitled]);
  const scratchpad = state.engine === "scratchpad";
  const packaged = !!home && (home.where === "path" || home.where === "workspace");
  // a .pst or a station folder of the open folder or hub; a shared page has one hub, and its station's path is in it
  const packagePath =
    packaged && (GUEST || JSON.stringify(home.at) === JSON.stringify(pageRoot)) ? home.path : undefined;
  const stationFlows: FlowItem[] | null | undefined = !flowRows
    ? flowRows
    : scratchpad
      ? flowsOnScratchpad(flowRows, GUEST)
      : packagePath
        ? flowsOnPackage(flowRows, packagePath)
        : [];
  // Import a flow…: the picked file waits for the hub's Save as picker, which says where it goes
  const [importing, setImporting] = useState<Picked | null>(null);
  const pickImport = async (picked: File) => {
    try {
      setImporting(readPicked(picked.name, await picked.text()));
      setFilePick("import");
    } catch (e) {
      failed("simplicial.msg.not-imported", e, { name: picked.name });
    }
  };
  const importIn = async (root: Root, path: string) => {
    const it = importing;
    setFilePick(null);
    setImporting(null);
    if (!it || !root.hub) return;
    const hub = hubOf(root.hub).name;
    try {
      const inHub = stationInHub(it.station, await listHub(root), GUEST);
      await writeFlowText(root, path, it.text);
      const name = stem(path),
        where = importedWhere(hub, path);
      notes.show(
        inHub
          ? toast("simplicial.msg.flow-imported", { name, where })
          : toast("simplicial.msg.flow-imported-no-station", {
              name,
              station: stationWords(it.station),
              hub,
              where,
            }),
      );
      readFlowsAgain();
    } catch (e) {
      failed("simplicial.msg.not-imported", e, { name: baseName(path) });
    }
  };
  // the File menu is the kit's (the same in every app); the rest is Simplicial's own
  const files = fileItems(
    fileMenu({
      noun: "flow",
      workspace: ws,
      file: booted && !noFlow,
      hubs: hubs.length > 0,
      recent: recentItems,
      onNew: newProject,
      onOpenFile: () => void openFile(),
      onOpenFolder: () => void openFolder(),
      onConnect: () => void askConnect(),
      onSave: saveFile,
      onSaveAs: () => void saveFileAs(),
      onCloseFile: closeFile,
      onCloseWorkspace: closeWorkspace,
      onSettings: () => dispatch({ type: "dialogs/settings", page: "general" }),
    }),
    running,
    example ? READ_ONLY : "",
  );
  // Screenshot and annotate (the kit's): Save writes into the hub's or folder's screenshots/; none in an example
  const shotRoot = ws ? rootOf(ws) : null;
  // Save results… (simplicial#466): the run notch's ⋯, Run › Save results… (Ctrl Alt S) and a Scope's Export open it;
  // the engine writes the file into the window's folder or hub from the run's results as it kept them
  const [resultsAsk, setResultsAsk] = useState<SaveResultsAsk | null>(null);
  const resultsWhy = whyNoResults(state.run ?? null, {
    running,
    root: !!shotRoot,
    readOnly: example ? READ_ONLY : "",
  });
  const askResults = (ask: SaveResultsAsk = {}) => {
    if (!resultsWhy) setResultsAsk(ask);
  };
  const writeResults = async (choice: ResultsChoice, replace: boolean) => {
    const spool = state.run?.results?.spool;
    if (!shotRoot || !spool) throw new Error(resultsWhy || "This run's results weren't kept");
    await saveResults(shotRoot, choice.path, saveBody(spool, choice, replace));
    setResultsAsk(null);
    notes.show(toast("simplicial.msg.results-saved", { path: choice.path, what: savedText(choice) }));
  };
  const shot = useScreenshot({
    app: "simplicial",
    folder: ws?.name,
    save:
      shotRoot && !example
        ? async (files) => {
            for (const f of files) await writeShot(shotRoot, f.path, f.data);
          }
        : null,
    // what is there: the name offered is free, and a file that is there isn't replaced without asking
    existing: shotRoot ? async () => (await listHub(shotRoot)).map((e) => e.path) : undefined,
    notify: notes.show,
  });
  const commands = [
    ...files,
    ...registry(
      {
        mode,
        page: shownPage,
        station,
        hidden: hid,
        focus: focusMode.on,
        console: consoleOpen,
        theme,
        running,
        whyNot,
        resultsWhy,
        flow: {
          lock,
          undo: history.canUndo,
          redo: history.canRedo,
          copy: picked,
          paste: !!flow.current?.canPaste(),
          arrange: canArrangeFlow(nodes, level),
          picked: !lock && (nodes.some((n) => n.selected) || edges.some((e) => e.selected)),
        },
        board: arranging,
        sampleTimes: sampleOverlay,
      },
      {
        setMode,
        go,
        toggle: fit.toggle,
        focus: focusMode.toggle,
        console: () => dispatch({ type: "dialogs/toggle", dialog: "console" }),
        setTheme: pickTheme,
        search: () => dispatch({ type: "dialogs/toggleSearch" }),
        run,
        cancel,
        player: () => player.current?.toggle(),
        station: () => open("picker"),
        runSettings: WITHOUT ? undefined : () => open("runSettings"),
        saveResults: () => askResults(),
        toolkits: WITHOUT ? undefined : () => dispatch({ type: "dialogs/toolkits" }),
        runtimes: () => void manageRuntimes().catch((e) => failed("simplicial.msg.launcher-not-opened", e)),
        report: () => window.open(ISSUES, "_blank", "noopener"),
        docs: openDocs,
        about: () => open("about"),
        shortcuts: () => dispatch({ type: "dialogs/settings", page: "shortcuts" }),
        undo: history.undo,
        redo: history.redo,
        cut: () => flow.current?.cut(),
        copy: () => flow.current?.copy(),
        paste: () => flow.current?.paste(),
        all: () => {
          go("flow");
          flow.current?.selectAll();
        },
        arrange: () => void flow.current?.arrange(),
        arrangeBoard,
        sampleTimes: () => setSampleOverlay((on) => !on),
        placePss,
      },
    ),
    ...exampleCommands(
      examples,
      (id) => void openAnExample(id),
      (e) =>
        offerExample({
          id: e.id,
          name: e.name,
          pkg: e.package!,
          version: e.version ?? undefined,
          index: e.index ?? undefined,
        }),
    ),
    ...(GUEST && !sharedView ? [] : hubCommands({ onFiles: showFiles, onSwitch: openSwitcher })).map((c) => ({
      ...c,
      enabled: !!ws,
      why: "no folder open",
    })),
    // the command search's, not a menu's: the files are chosen in Show files
    {
      id: "package.make",
      label: MAKE_LABEL,
      menu: "files",
      group: "files",
      enabled: !!ws && chosenFiles.length > 0,
      why: ws ? describe(MAKE_WHY) : "no folder open",
      meta: chosenFiles.length ? `${chosenFiles.length} file${chosenFiles.length === 1 ? "" : "s"}` : undefined,
      run: () => makeFrom(chosenFiles),
    },
    ...(GUEST
      ? [
          {
            id: "file.signOut",
            label: "Sign out of shared hub",
            menu: "file",
            group: "session",
            run: () =>
              guard(() => {
                const form = document.createElement("form");
                form.method = "post";
                form.action = `${HUB_BASE}/auth/sign-out`;
                document.body.append(form);
                form.submit();
              }),
          },
        ]
      : []),
    ...shot.commands,
  ];
  // none while Save results is open: the kit's Dialog is modal and the registry waits (Ctrl R started a run behind it, simplicial#554)
  useShortcuts(booted ? commands : []);

  /** Quick add at a point: the cursor over the Flow, else a third down its middle; only where the Flow is in view. */
  const quickAdd = (at?: { x: number; y: number }) => {
    const r = flowBody.current?.getBoundingClientRect();
    if (!r || !flowInView || lock) return;
    dispatch({
      type: "dialogs/search",
      at: at ?? mouse.current ?? { x: r.left + r.width / 2 - 200, y: r.top + r.height / 3 },
    });
  };
  const flowInView = (mode !== "navigator" || shownPage === "flow") && !(mode === "lookout" && shut("fl"));
  // Esc cancels a run, else leaves a replay (once nothing floats: menus, the Console and the search take Esc first); / is
  // quick add; F1 the docs (pageKeys.ts)
  usePageKeys(
    { booted, running, replay: !!state.replay, search: !!search },
    { cancel, "leave-replay": () => replay.exit(), "quick-add": () => quickAdd() },
  );

  // Ctrl K: the registry's commands, the catalog's blocks and the variables; quick add: the blocks alone, by toolkit
  const blocks = useMemo(() => addableBlocks(state.blocks), [state.blocks]);
  const blockList = blockItems(blocks, (b) => {
    if (search?.at) flow.current?.place(b, search.at);
  });
  // Ctrl K lists stations from this station's local catalogue or the shared hub's running stations and visible packages.
  const chooseStation = (station: Found) =>
    guard(() => {
      if (station.url) return openStation(station.url);
      if (!GUEST || !ws?.hub || !station.path) return;
      const hub = ws.hub;
      void (async () => {
        try {
          const current = (await listHub({ hub })).find(
            (row) => row.kind === "file" && row.path === station.path,
          )?.station;
          if (!current?.name || !current.sha256 || !/^[a-f\d]{64}$/i.test(current.sha256))
            throw new Error("That station package is no longer available in this hub.");
          await switchTo({ hub, path: station.path }, null, { sha256: current.sha256 });
        } catch (e) {
          failed("simplicial.msg.station-not-started", e, { station: station.name });
        }
      })();
    });
  const connected = useMemo(() => {
    const station = connectedSharedScratchpad(GUEST && state.connection === "open", state.engine, URL_, APP_BASE);
    return station
      ? { url: `${APP_BASE}/ws/station/${station.port}`, name: station.engine, port: station.port }
      : undefined;
  }, [state.connection, state.engine]);
  const stations = useStations(!!search && !search.at, 0, URL_, connected, ws?.hub).found;
  const searchList: SearchItem[] = search?.at
    ? blockList
    : searchItems({
        commands,
        blocks: blockList,
        stations,
        url: URL_,
        openStation: chooseStation,
        variables: state.variables,
        varValues: state.varValues,
        showVariables: () => fit.toggle("r", false),
      });
  // Ctrl K's line over the keys for an example of a package you don't have: what Enter does
  const exampleFooter = (sel: SearchItem | undefined) => {
    const e =
      sel?.group === EXAMPLES_TO_INSTALL_LABEL
        ? examples.find((x) => `example:${x.id}` === sel.id && x.source === "index")
        : undefined;
    return e ? exampleLine(e) : undefined;
  };

  // a finished clock run on the timeline: the notch's line scrubs it (ReplayBar.tsx)
  const span =
    !running && state.runDefaults.mode === "clock" && state.run ? runSpan(state.traces, state.sceneHistory) : null;
  const notch = (
    <RunNotch
      run={state.run ?? null}
      running={running}
      whyNot={whyNot}
      onRun={run}
      onCancel={cancel}
      clock={state.runDefaults.mode === "clock"}
      defaults={state.runDefaults}
      value={runSettings}
      onChange={setRun}
      replay={state.replay}
      playback={state.playback}
      span={span}
      controls={replay}
      note={
        span
          ? thinNote(state.sceneHistory.thinned, state.sceneHistory.span(), state.sceneHistory.frames.length)
          : undefined
      }
      native={state.native}
      failed={state.run?.error ?? (state.failed.length ? `${state.failed[0]} failed` : state.run?.logged)}
      onSettings={WITHOUT ? undefined : () => open("runSettings")}
      saveResults={{ why: resultsWhy, run: () => askResults() }}
      handle={player}
    />
  );
  const [hoverVar, setHoverVar] = useState<string | null>(null); // the Variables row the pointer is on: its blocks are marked
  const boundable = useMemo(() => bindable(state.variables, live), [state.variables, live]);
  const vars = useMemo(
    () => ({
      list: boundable,
      values: state.varValues,
      show: () => fit.toggle("r", false),
      hover: hoverVar,
      hints: boundable.map((v) => ({
        name: v.name,
        of: v.type,
        type: typeLine(v),
        value: valueText(v.expr ? state.varValues[v.name] : (v.value ?? state.varValues[v.name]), v.type),
      })),
    }),
    [boundable, state.varValues, hoverVar],
  ); // eslint-disable-line react-hooks/exhaustive-deps
  /** A block picked in the Console, the Station or the Board: the Flow page, the block picked on the canvas, on its
   *  level, in view. */
  const showBlock = (id: string) => {
    go("flow");
    const n = nodes.find((x) => x.id === id);
    if (!n) return;
    setNodes((ns) => selectOnly(ns, id));
    setLevel(shownLevel(n, nodes));
    window.setTimeout(() => void fitView({ nodes: [{ id }], duration: 300, maxZoom: 1.2, padding: 0.6 }), 520); // once the page has slid in
  };
  // a pane that is a side panel in this mode; Lookout's Station and Flow are sized by their edge, the grid following
  const drawer = (p: Pane, on: boolean) =>
    on
      ? {
          ...fit.panel(p),
          ...(p === "st"
            ? { width: stationW, onWidth: setStationW, mainMin: PAGES_MIN, defaultWidth: LOOK_W.st }
            : p === "fl"
              ? { width: flowW, onWidth: setFlowW, mainMin: PAGES_MIN, defaultWidth: LOOK_W.fl }
              : {}),
        }
      : {};
  const inert = (p: Page) => mode === "navigator" && p !== shownPage;

  return (
    <DocsScope docs={docsAt()}>
      <div
        className={`win frame${still ? " still" : ""}${station ? "" : " nost"}${(["st", "fl", "bd"] as Pane[]).map((p) => (shut(p) ? ` hide-${p}` : "")).join("")}`}
        data-mode={mode}
      >
        <Morph
          app="simplicial"
          label="Simplicial"
          ready={booted}
          failed={!!startFailed && !installing}
          say="Starting the station"
          before={settled}
        />
        {/* its server or its station another's now (their session stopped, another took the port): it says so (#395) */}
        <HelpScope id={HELP["server-gone"]}>
          <ServerGone app="Simplicial" url={URL_ ? [PAGE_SERVER, URL_] : PAGE_SERVER} />
        </HelpScope>
        <Bar
          people={
            sharedView ? (
              <HubPeople hub={sharedView} open={(p) => openHubFile(p, { explicit: true })} />
            ) : (
              hub && <People people={people} open={(path) => guard(() => void openIn({ hub }, path))} />
            )
          }
          booted={booted}
          commands={commands}
          well={
            ws && (
              <WorkspaceWell
                workspace={ws}
                home={userHome}
                recent={recentItems}
                hubs={hubs}
                opening={opener.opening}
                onOpenFolder={() => void openFolder()}
                onConnect={!GUEST && hubs.length ? () => void askConnect() : undefined}
                onClose={closeWorkspace}
                onSwitchHub={GUEST ? undefined : (id) => connect(id)}
                onNewHub={GUEST ? undefined : newHub}
                onFiles={showFiles}
                onHubFiles={GUEST && ws.hub ? showFiles : undefined}
                filesOpen={fly}
                barFold={1}
                onOpenInMalachite={
                  ws.hub
                    ? () =>
                        void openPage(
                          { app: "malachite", label: appLabels.malachite ?? "Malachite" },
                          () => openInMalachite(ws.hub!),
                          { mode: shared.open, before: settled, path: "" },
                        ).catch((e) => failed("simplicial.msg.malachite-not-opened", e))
                    : undefined
                }
                onUseFolder={GUEST ? undefined : () => void openFolder()}
              />
            )
          }
          mode={mode}
          onMode={setMode}
          station={station}
          fit={fit}
          console={consoleOpen}
          onConsole={() => dispatch({ type: "dialogs/toggle", dialog: "console" })}
          errors={errors}
          conKey={conKey}
          notes={notes}
        />

        {!booted ? (
          <StationSplash
            ready={!!state.engine}
            onReady={() => setBooted(true)}
            onLog={showLog}
            start={start}
            retrying={retrying}
            url={URL_}
            retry={
              OPENING.start
                ? () => void switchTo(OPENING.start!, OPENING.open ?? null, { use: OPENING.use })
                : undefined
            }
            without={
              OPENING.open
                ? () =>
                    reloadAt(
                      `${location.pathname}?${toSearch({ open: OPENING.open, nostation: true }, location.search)}${location.hash}`,
                    )
                : undefined
            }
            failed={failed}
          />
        ) : (
          <>
            <PageRail
              help={HELP.pages}
              label="Pages"
              page={shownPage}
              onPage={(p) => go(p as Page)}
              aside={mode !== "navigator"}
              pages={[
                {
                  id: "station",
                  label: "Station",
                  icon: "a-station",
                  keys: "Alt 1",
                  why: station ? undefined : NO_STATION,
                },
                { id: "flow", label: "Flow", icon: "a-flow", keys: "Alt 2" },
                { id: "board", label: "Board", icon: "a-board", keys: "Alt 3", count: running ? "live" : undefined },
              ]}
            />
            <div className="main">
              <div className="pages bay">
                {flyout}
                {previewWindow}
                {opened && (
                  <div style={{ display: "contents" }} data-help={HELP["example-banner"]}>
                    <ExampleBanner
                      name={opened.name}
                      pkg={examplePackage(
                        examples.find((x) => x.id === opened.id && x.source !== "index") ?? {
                          package: null,
                          version: null,
                        },
                      )}
                      folder={opened.to && tilde(opened.to, userHome)}
                      onCopy={() => void copyExampleTo()}
                    />
                  </div>
                )}
                {needsNotices}
                {showStart && (
                  <StationPage
                    name={scratchpad ? SCRATCHPAD_NAME : packaged ? home.name : state.engine}
                    version={packaged ? home.version : undefined}
                    line={
                      scratchpad
                        ? SCRATCHPAD_LINE
                        : packaged
                          ? home.at?.folder
                            ? tilde(`${home.at.folder}/${home.path}`, userHome)
                            : home.path
                          : URL_.replace(/^wss?:\/\//, "")
                    }
                    package={!scratchpad && packaged && home.path.endsWith(".pst")}
                    provides={providesOf(state.blocks, state.engine, scratchpad)}
                    flows={stationFlows ? openFirst(stationFlows, file?.path) : stationFlows}
                    hub={ws?.kind === "hub"}
                    hubs={hubs.length > 0}
                    recent={recent}
                    home={userHome}
                    opening={opener.opening}
                    onChooseStation={() => open("picker")}
                    onOpenPst={() => void openFile(["pst"])}
                    onNew={newProject}
                    onFlow={(f) => (f.open ? setStationPageOver(false) : pageRoot && void openIn(pageRoot, f.path))}
                    onImport={(f) => void pickImport(f)}
                    onOpenFolder={() => void openFolder()}
                    onOpenFile={() => void openFile()}
                    onConnect={() => void askConnect()}
                    onRecent={openRecent}
                  />
                )}
                <div
                  ref={pcol}
                  className="pcol"
                  hidden={showStart}
                  style={
                    {
                      "--i": pages.indexOf(shownPage),
                      // Lookout's drawers: the columns are the panels' widths (a hidden one is a slim bar: app.css)
                      ...(mode === "lookout"
                        ? {
                            ...(shut("st") ? {} : { "--stw": `${stationW}px` }),
                            ...(shut("fl") ? {} : { "--flw": `${flowW}px` }),
                          }
                        : {}),
                    } as CSSProperties
                  }
                >
                  <Split
                    className="commander-board-split"
                    direction="column"
                    sized="end"
                    size={boardSplitSize}
                    defaultSize={BOARD_HEIGHT}
                    min={BOARD_HEIGHT_MIN}
                    max={boardHeightMax}
                    otherMin={boardSplitOtherMin}
                    onSize={keepBoardHeight}
                    label="Board height"
                  >
                    <div className="commander-pages">
                      {station && (
                        <StationPanel
                          state={state}
                          send={send}
                          view={stationView}
                          inert={inert("station")}
                          focus={shownPage === "station"}
                          drawer={drawer("st", mode === "lookout")}
                          locked={running || example}
                          changed={changes.overrides.objects}
                          onBlock={showBlock}
                          vars={vars}
                        />
                      )}
                      <FlowPanel
                        inert={inert("flow")}
                        focus={shownPage === "flow"}
                        drawer={drawer("fl", mode === "lookout")}
                        file={file ? fileName : "untitled.psf"}
                        where={file ? [ws?.name, file.path].filter(Boolean).join(" · ") : "Not saved yet"}
                        dirty={project.dirty}
                        live={!!liveFlow}
                        room={
                          liveFlow?.room && file?.hub
                            ? { hub: file.hub, path: file.path, session: liveFlow.room }
                            : undefined
                        }
                        sharing={
                          original && file?.hub && ws?.hub === file.hub && !example && !WITHOUT
                            ? sharing.control(project, autoJoin)
                            : undefined
                        }
                        locked={lock}
                        onLibrary={() => open("library")}
                        body={flowBody}
                        mouse={mouse}
                        runStates={runStates}
                        onBlocks={onBlocks}
                        vars={vars}
                        sampleTimes={sampleOverlay ? state.sampleTimes : undefined}
                        blocks={state.blocks}
                        connectors={state.connectors}
                        nodes={nodes}
                        edges={edges}
                        setNodes={setNodes}
                        setEdges={setEdges}
                        onNodesChange={onNodesChange}
                        onEdgesChange={onEdgesChange}
                        active={booted && flowInView}
                        minimap={minimap && mode === "navigator" && shownPage === "flow"}
                        level={level}
                        setLevel={setLevel}
                        lock={lock || inLinked}
                        controls={flow}
                        onQuickAdd={quickAdd}
                        onMask={setMaskOf}
                        fit={FIT}
                        onLocate={locate}
                      />
                    </div>
                    <BoardPanel
                      inert={inert("board")}
                      focus={shownPage === "board"}
                      main={mode === "lookout"}
                      drawer={drawer("bd", mode === "commander")}
                      folded={mode === "commander" && hid("bd")}
                      onArrange={arrangeBoard}
                      state={state}
                      send={send}
                      monitors={monitors}
                      layout={layout}
                      custom={!!saved}
                      onSave={setBoard}
                      arrange={arranging}
                      onBlock={showBlock}
                      taps={taps}
                      onTap={tap}
                      saveResults={{
                        why: resultsWhy,
                        run: (monitor, range) => askResults({ monitor, range }),
                      }}
                      onToolkits={
                        WITHOUT
                          ? undefined
                          : (name) => {
                              dispatch({ type: "dialogs/toolkits", asked: name });
                            }
                      }
                    />
                  </Split>
                </div>
                {!showStart && notch}
              </div>
              <Variables
                {...fit.panel("r")}
                width={varsW}
                onWidth={setVarsW}
                list={state.variables}
                values={state.varValues}
                error={state.varError}
                locked={running || WITHOUT || example}
                readOnly={example ? READ_ONLY : liveFlow?.lock || undefined}
                onHover={setHoverVar}
                renameError={(from, to) => {
                  try {
                    renameDefinitions(state.variables, from, to);
                    renamedIn(nodes, from, to);
                    return "";
                  } catch (e) {
                    return e instanceof Error ? e.message : String(e);
                  }
                }}
                onChange={(variables, rename) => {
                  if (liveFlow && variables.length < state.variables.length) {
                    try {
                      for (const { name } of state.variables)
                        if (!variables.some((v) => v.name === name)) {
                          renameDefinitions(variables, name);
                          renameBindings(project.view.flow, name);
                        }
                    } catch (error) {
                      return failed("simplicial.msg.not-saved", error, { name: fileName });
                    }
                  }
                  if (rename) setNodes(renamedIn(nodes, rename.from, rename.to));
                  send({ type: "variables.set", variables });
                }}
                starter={state.starter.variables}
                changed={changedVars}
                station={state.engine}
                live={live}
                liveFrom={state.remoteSource || state.pageSource}
              />
            </div>
          </>
        )}

        {(picker || (!booted && retrying && !startFailed && !OPENING.start && !pending)) && (
          <StationPicker
            current={URL_}
            hub={ws?.hub}
            connected={connected}
            wait={!booted}
            onClose={() => close("picker")}
            onStation={chooseStation}
            onAddress={(url) => guard(() => openStation(url))}
            onOpenPst={() => void openFile(["pst"])}
            recentPst={recent.filter((e) => e.kind === "file" && e.path.endsWith(".pst")).map((e) => e.path)}
            onRecent={openPath}
          />
        )}
        {about && <AboutWindow engine={state.engine} version={state.version} onClose={() => close("about")} />}
        {resultsAsk && state.run && (
          <SaveResultsDialog
            run={state.run}
            monitors={Object.keys(monitors)}
            flowPath={file?.path}
            fidelity={fidelity(runSettings, state.runDefaults)}
            ask={resultsAsk}
            onSave={writeResults}
            onClose={() => setResultsAsk(null)}
          />
        )}
        {runDialog && (
          <RunSettingsDialog
            defaults={state.runDefaults}
            value={runSettings}
            onChange={setRun}
            onClose={() => close("runSettings")}
            name={state.engine || undefined}
            integrated={state.run?.integrated}
          />
        )}
        {settings && (
          <HelpScope id={HELP.settings}>
            <SettingsWindow
              key={settings}
              page={settings}
              onClose={() => close("settings")}
              settings={shared}
              set={set}
              station={state.engine || undefined}
              address={URL_}
              runDefaults={state.runDefaults}
              workspace={ws}
              home={userHome}
              onMalachite={
                ws?.hub
                  ? () => void openInMalachite(ws.hub!).catch((e) => failed("simplicial.msg.malachite-not-opened", e))
                  : undefined
              }
              commands={commands}
            />
          </HelpScope>
        )}
        {consoleOpen && (
          <HelpScope id={HELP.console}>
            <ConsoleWindow
              logs={state.logs}
              errors={errors}
              onClose={() => close("console")}
              triggerRef={conKey}
              onBlock={
                booted
                  ? (id) => {
                      close("console");
                      showBlock(id);
                    }
                  : undefined
              }
            />
          </HelpScope>
        )}
        {toolkits && (
          <HelpScope id={HELP.toolkits}>
            <Toolkits
              toolkits={state.toolkits}
              connected={state.connection === "open"}
              version={state.version}
              station={state.engine || undefined}
              asked={toolkits.asked}
              send={send}
              onClose={() => {
                close("toolkits");
              }}
            />
          </HelpScope>
        )}
        {maskOf && (
          <MaskDialog
            id={maskOf}
            nodes={nodes}
            known={boundable}
            setNodes={setNodes}
            lock={lock}
            onClose={() => setMaskOf(null)}
            onSave={(path) =>
              savePss(maskOf, path).catch((e) => {
                failed("simplicial.msg.not-saved", e, { name: path });
                return null;
              })
            }
          />
        )}
        {library && !lock && (
          <BlockLibrary
            blocks={blocks}
            toolkits={state.toolkits}
            subsystems={shelf}
            onClose={() => close("library")}
            onToolkits={() => {
              close("library");
              dispatch({ type: "dialogs/toolkits" });
            }}
            used={nodes
              .filter(isBlock)
              .reduce<Record<string, number>>(
                (m, n) => ({ ...m, [n.data.def.type]: (m[n.data.def.type] ?? 0) + 1 }),
                {},
              )}
            onAdd={(b) => {
              // in the middle of the Flow in view, as quick add does at the cursor
              const r = flowBody.current?.getBoundingClientRect();
              if (r) flow.current?.place(b, { x: r.left + r.width / 2, y: r.top + r.height / 2 });
              close("library");
            }}
            onPlace={(c) => {
              // a package's subsystem: a copy, as a file from outside the hub (the package keeps the original)
              close("library");
              placeCopy(
                c.pss,
                c.id,
                `From the package ${c.package}: a copy, so it stays as it is when the package changes`,
              );
            }}
          />
        )}
        {switcherDialog}
        {search && (
          <HelpScope id={HELP.search}>
            <Search
              items={searchList}
              footer={search.at ? undefined : exampleFooter}
              at={search.at}
              action={search.at ? "add here" : "run"}
              onClose={() => close("search")}
              scopes={search.at ? [] : ["All", "Commands", "Blocks", "Variables", "Stations"]}
              placeholder={search.at ? "Add a block here" : "Search commands, blocks, variables and stations"}
            />
          </HelpScope>
        )}
        {subsystemPicker}
        <WorkflowDialogs
          ws={ws}
          wsHub={wsHub}
          hubs={hubs}
          hubOf={hubOf}
          opening={opener.opening}
          finding={finding}
          foundIt={foundIt}
          openIn={openIn}
          saveName={file ? stem(file.path) : state.engine}
          saveIn={saveIn}
          importing={importing}
          importIn={importIn}
          closeImport={() => {
            setFilePick(null);
            setImporting(null);
          }}
          openLocal={() => openLocal()}
          newHub={newHub}
          connect={connect}
          workInFolder={workInFolder}
          apps={appLabels}
          notes={notes}
          offer={offer}
          offerKey={offerKey}
          exampleOfferAdapter={exampleOfferAdapter}
          closeOffer={closeOffer}
          copyTo={copyTo}
          openPath={openPath}
        />
        <UnsavedAsk
          name={file ? fileName : "untitled.psf"}
          dirty={dirty}
          write={() => {
            const root = rootOf(file);
            return root && file ? writeIn(root, file.path) : null;
          }}
          saveAs={() => void saveFileAs()}
          discard={() => {
            liveFlow?.discard();
            project.discard();
          }}
          failed={failed}
        />
        {project.notice && <ProjectNotice notice={project.notice} onClose={project.close} />}
        {review && (
          <Review
            misfits={kept}
            station={home ? named(home) : state.engine}
            file={file ? stem(file.path) : "this flow"}
            onApply={(keep) => {
              setKept(keep);
              close("review");
            }}
            onClose={() => close("review")}
          />
        )}
        {shot.element}
        <Toasts toasts={notes.toasts} onDismiss={notes.dismiss} />
      </div>
    </DocsScope>
  );
}
