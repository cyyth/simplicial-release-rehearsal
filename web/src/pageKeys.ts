// The page's own keys, beside the registry's shortcuts (menus.ts): Esc cancels a run, else leaves a replay; `/` is quick
// add; F1 opens the docs (docs.ts). Only once nothing else took the key: a field, the menus and the command search, the
// run notch's Esc closing it; and none but F1 behind a dialog.
import { dialogOpen, ownKeys, typing } from "@paperboatlab/ui";
import { useEffect, useRef } from "react";
import { f1Key } from "./docs.ts";

/** What a page key does. */
export type PageKey = "cancel" | "leave-replay" | "quick-add";

/** What the page is doing, as its keys need it. */
export type PageKeyState = { booted: boolean; running: boolean; replay: boolean; search: boolean };

type Pressed = Pick<KeyboardEvent, "key" | "defaultPrevented" | "target" | "ctrlKey" | "metaKey" | "altKey">;

/** The page key `e` is, if any: none before the splash hands over, nor one with Ctrl, Alt or Meta. */
export function pageKey(e: Pressed, s: PageKeyState): PageKey | null {
  // a key something took already (the run notch's Esc closing it) is not the page's
  if (!s.booted || e.defaultPrevented || typing(e.target) || ownKeys(e.target) || e.ctrlKey || e.metaKey || e.altKey)
    return null;
  if (e.key === "Escape" && s.running) return "cancel";
  if (e.key === "Escape" && s.replay) return "leave-replay";
  if (e.key === "/" && !s.search) return "quick-add";
  return null;
}

/** Listen for the page keys, and F1. One listener for good, the latest state through a ref: one added again on each
 *  render can be taken off during the very key that re-renders the page, as the run notch's Esc does, and never hear it. */
export function usePageKeys(s: PageKeyState, act: Record<PageKey, () => void>) {
  const onKey = useRef<(e: KeyboardEvent) => void>(() => {});
  onKey.current = (e: KeyboardEvent) => {
    const k = pageKey(e, s);
    if (!k || dialogOpen()) return;
    e.preventDefault();
    act[k]();
  };
  // F1: the docs' page of the panel or dialog with the focus, else Simplicial's docs
  useEffect(() => {
    addEventListener("keydown", f1Key);
    return () => removeEventListener("keydown", f1Key);
  }, []);
  useEffect(() => {
    const on = (e: KeyboardEvent) => onKey.current(e);
    addEventListener("keydown", on);
    return () => removeEventListener("keydown", on);
  }, []);
}
