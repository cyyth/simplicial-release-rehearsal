// The top bar shows up to 4 colored PersonDisc initials (+N overflow) grouped by stable actor identity.
// Opening People shows a heading-free menu of names, connection status, and accessible open flows.
import { MenuKey, PersonDisc } from "@paperboatlab/ui";
import { barPresence, presenceDiscs, type HubPresence } from "./presence.ts";

export function People({ people, open }: { people: readonly HubPresence[]; open: (path: string) => void }) {
  if (!people.length) return null;
  const rows = presenceDiscs(people);
  const { visible, overflow } = barPresence(rows);
  return (
    <MenuKey
      menu="People"
      label="People"
      plain
      className="key quiet"
      align="end"
      items={rows.map(({ actor, flow, place, disc }) => ({
        id: `${actor}:${flow ?? ""}`,
        label: disc.name,
        mark: <PersonDisc {...disc} small />,
        meta: place,
        disabled: !flow,
        run: () => flow && open(flow),
      }))}
    >
      {visible.map(({ actor, disc }) => (
        <PersonDisc key={actor} {...disc} />
      ))}
      {overflow > 0 && `+${overflow}`}
    </MenuKey>
  );
}
