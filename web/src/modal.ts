// What a modal dialog needs that the kit's Dialog doesn't give it (simplicial#554, S4 and S5): the page's shortcuts
// stay off while it is open (App's useShortcuts is given none; Ctrl R started a run under Save results), the browser's
// own reload with them, and Tab goes round inside it instead of out to the page. The Dialog only focuses its first
// button when it opens.
import { commandKey } from "@paperboatlab/ui";
import { useEffect } from "react";

const TABBABLE =
  'a[href], button:not([disabled]), input:not([disabled]), select:not([disabled]), textarea:not([disabled]), [tabindex]:not([tabindex="-1"])';

/** The topmost dialog's scrim: a dialog opened over this one (Replace?) is the one that holds the focus. */
const topScrim = (): HTMLElement | null => [...document.querySelectorAll<HTMLElement>(".dialog-scrim")].at(-1) ?? null;

/** What Tab can reach in `root`, in order: not what is disabled or hidden. */
export function tabbables(root: Element): HTMLElement[] {
  return [...root.querySelectorAll<HTMLElement>(TABBABLE)].filter((el) => el.getClientRects().length > 0);
}

/** Where Tab (or Shift Tab, `back`) must go from `at` among `list` to stay inside: the first or last at an end, or from
 *  something not in the list; `undefined` when the browser's own step stays inside. */
export function tabTarget<T>(list: readonly T[], at: unknown, back: boolean): T | undefined {
  if (!list.length) return undefined;
  const i = list.indexOf(at as T);
  if (i < 0) return back ? list[list.length - 1] : list[0];
  if (!back && i === list.length - 1) return list[0];
  if (back && i === 0) return list[list.length - 1];
  return undefined;
}

/** Ctrl R, Cmd R and F5: the browser's reload, which would end the run's results under the dialog. */
export const isReload = (e: Pick<KeyboardEvent, "key" | "ctrlKey" | "metaKey" | "altKey">) =>
  e.key === "F5" || (commandKey(e) && !e.altKey && e.key.toLowerCase() === "r");

/** While the calling dialog is mounted: Tab kept inside the topmost dialog, and the browser's reload off. */
export function useModal(): void {
  useEffect(() => {
    // a press on a dialog's own text focuses the dialog, not the page: so Tab still starts inside it
    const focusable = () => document.querySelectorAll<HTMLElement>(".dialog").forEach((d) => (d.tabIndex = -1));
    const onKey = (e: KeyboardEvent) => {
      if (isReload(e)) return e.preventDefault();
      if (e.key !== "Tab" || e.ctrlKey || e.metaKey || e.altKey) return;
      const scrim = topScrim();
      if (!scrim) return;
      focusable();
      const to = tabTarget(tabbables(scrim), document.activeElement, e.shiftKey);
      if (!to) return;
      e.preventDefault();
      to.focus();
    };
    focusable();
    document.addEventListener("keydown", onKey, true);
    document.addEventListener("pointerdown", focusable, true);
    return () => {
      document.removeEventListener("keydown", onKey, true);
      document.removeEventListener("pointerdown", focusable, true);
    };
  }, []);
}
