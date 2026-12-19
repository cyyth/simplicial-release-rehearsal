// Before the open flow is replaced or closed: Save, Don't save, Cancel (the kit's Unsaved), when it has changes. The
// question is the workflow's (state/workflow.ts, `unsaved`): what is closing, and what follows an answer.
import { HelpScope } from "@paperboatlab/ui";
import { Unsaved } from "@paperboatlab/ui/workspace";
import { useRef, type MutableRefObject } from "react";
import { HELP } from "./docs.ts";
import type { MessageId, Values } from "./messages.ts";
import { useWorkflow } from "./state/page.tsx";
import { settleUnsaved } from "./state/workflow.ts";

/** `guard(then, closing)`: `then` at once when the work is saved (`dirty` false), else after the question's Save or
 *  Don't save; `closing`: what goes with it (the folder, the hub). `settled()`: the same as a promise, for the window
 *  leaving for another app (Cancel stays: it resolves false). `dirty` through a ref: a step after Save or Don't save runs in the
 *  closure of the render that asked. */
export function useGuard(dirty: boolean) {
  const { setUnsaved } = useWorkflow();
  const ref = useRef(false);
  ref.current = dirty;
  const guard = (proceed: () => void, closing?: string) => (ref.current ? setUnsaved({ closing, proceed }) : proceed());
  return { guard, settled: () => settleUnsaved(ref.current, setUnsaved), dirty: ref };
}

/** The question, while the workflow asks it. `name`: the flow's file; `dirty`: useGuard's; `write`: save it where it
 *  is, null when it has no place yet (then `saveAs` asks where, and what was closing waits for another go); `discard`:
 *  Don't save; `failed`: say an error. */
export function UnsavedAsk({
  name,
  dirty,
  write,
  saveAs,
  discard,
  failed,
}: {
  name: string;
  dirty: MutableRefObject<boolean>;
  write: () => Promise<unknown> | null;
  saveAs: () => void;
  discard: () => void;
  failed: (id: MessageId, err: unknown, params?: Values) => void;
}) {
  const { unsaved, setUnsaved } = useWorkflow();
  if (!unsaved) return null;
  return (
    <HelpScope id={HELP.unsaved}>
      <Unsaved
        name={name}
        closing={unsaved.closing}
        onClose={() => {
          const u = unsaved;
          setUnsaved(null);
          u.cancel?.();
        }}
        onSave={() => {
          const u = unsaved;
          setUnsaved(null);
          let writing: Promise<unknown> | null;
          try {
            writing = write();
          } catch (e) {
            u.cancel?.();
            failed("simplicial.msg.not-saved", e, { name });
            return;
          }
          if (!writing) {
            u.cancel?.();
            return void saveAs(); // a new flow: Save as… asks where; closing waits for another go
          }
          writing.then(
            (saved) => {
              if (saved === false) return void u.cancel?.(); // the file changed or was replaced during Save
              dirty.current = false;
              u.proceed();
            },
            (e) => {
              u.cancel?.();
              failed("simplicial.msg.not-saved", e, { name });
            },
          );
        }}
        onDiscard={() => {
          const u = unsaved;
          setUnsaved(null);
          discard();
          dirty.current = false;
          u.proceed();
        }}
      />
    </HelpScope>
  );
}
