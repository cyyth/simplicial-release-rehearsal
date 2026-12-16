// The questions the page asks before a flow opens on a station that isn't this window's (projectSession.ts's Notice,
// shown by ProjectNotice.tsx): E1 Can't find, E5 Open it on its station, #263 a started station with another name,
// Find the station…'s other station, and a .pst picked while the window works on another. Each answer is the page's
// (App.tsx), handed in. Pure, so it is tested.
import type { Notice } from "./projectSession.ts";
import type { StationRef } from "./protocol.ts";
import { say } from "./messages.ts";
import { named, startedNote } from "./stationLink.ts";

/** E1: no station found anywhere it looked (`looked`). `find`: Find the station… (only in a hub). */
export const cantFindNotice = (
  made: StationRef,
  file: string,
  looked: [string, string][] | undefined,
  act: { find?: () => void; without: () => void },
): Notice => ({
  title: `Can't find ${named(made)}`,
  text: [
    `${file} is a flow on ${made.name}${made.path ? `, and points to ${made.path}, which isn't there` : ""}. No station called ${made.name} is anywhere else Simplicial looked:`,
  ],
  looked,
  actions: [
    ...(act.find ? [{ label: "Find the station…", primary: true, run: act.find }] : []),
    { label: "Open without a station", run: act.without },
    { label: "Cancel" },
  ],
});

/** In E1's place for a flow on the scratchpad, when another Simplicial's is on its port (#574). */
export const otherScratchpadNotice = (file: string, port: number, without: () => void): Notice => {
  const { title, detail } = say("simplicial.msg.other-scratchpad", { port, file });
  return {
    title,
    text: [detail ?? ""],
    actions: [{ label: "Open without a station", run: without }, { label: "Cancel" }],
  };
};

/** E5: the flow `file`'s station (`to`) isn't this window's (`engine`). */
export const otherStationNotice = (
  file: string,
  engine: string,
  to: string,
  act: { switch: () => void; newWindow: () => void },
): Notice => ({
  title: `Open ${file} on ${to}?`,
  text: [
    `This window works on ${engine}. Switch it to ${to}, or open ${file} in a new window and keep ${engine} here.`,
  ],
  actions: [
    { label: "Switch", primary: true, run: act.switch },
    { label: "New window", run: act.newWindow },
    { label: "Cancel" },
  ],
});

/** #263: the station this window started for the flow calls itself another name than the flow's. */
export const startedOtherNotice = (file: string, flow: string, engine: string, open: () => void): Notice => ({
  ...startedNote(file, flow, engine),
  actions: [{ label: "Open on this station", primary: true, run: open }, { label: "Cancel" }],
});

/** Find the station… picked another station (`st`) than the flow's (`made`). */
export const notThisNotice = (
  file: string,
  st: { name: string; version?: string },
  made: StationRef,
  use: () => void,
): Notice => ({
  title: `This is ${st.name}, not ${made.name}`,
  text: [`Open ${file} on ${named(st)}? Its changes that don't fit ${st.name} are kept in the file.`],
  actions: [{ label: "Use it", primary: true, run: use }, { label: "Cancel" }],
});

/** A .pst picked (`st`, as the listing has it, else its file `name`) while the window works on another station. */
export const openStationNotice = (
  st: { name: string } | undefined,
  name: string,
  engine: string,
  act: { switch: () => void; newWindow: () => void },
): Notice => ({
  title: `Open ${st ? st.name : name}?`,
  text: [
    `This window works on ${engine}. Switch it to ${st?.name ?? "that station"} (a new flow on its starter), or open it in a new window.`,
  ],
  actions: [
    { label: "Switch", primary: true, run: act.switch },
    { label: "New window", run: act.newWindow },
    { label: "Cancel" },
  ],
});
