// Simplicial supplies stable actor identity, location, connection wording and destination. The kit owns the menu, initials and overflow.
import { PeopleMenu } from "@paperboatlab/ui";
import { peopleMenuRows, type HubPresence } from "./presence.ts";

export function People({ people, open }: { people: readonly HubPresence[]; open: (path: string) => void }) {
  return <PeopleMenu rows={peopleMenuRows(people)} open={open} />;
}
