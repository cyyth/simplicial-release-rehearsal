export type ShortcutModifier = {
  key: "Meta" | "Control";
  code: "MetaLeft" | "ControlLeft";
  virtualKeyCode: 91 | 17;
  mask: 4 | 2;
};

export function shortcutModifier(platform: NodeJS.Platform = process.platform): ShortcutModifier {
  return platform === "darwin"
    ? { key: "Meta", code: "MetaLeft", virtualKeyCode: 91, mask: 4 }
    : { key: "Control", code: "ControlLeft", virtualKeyCode: 17, mask: 2 };
}

/** The key name used by Playwright for the platform's Ctrl/Command shortcut modifier. */
export function shortcut(key: string, platform: NodeJS.Platform = process.platform): string {
  return `${shortcutModifier(platform).key}+${key}`;
}

/** Convert the CDP Control bit used by existing tests to the Meta bit on macOS. */
export function platformModifiers(modifiers: number, platform: NodeJS.Platform = process.platform): number {
  if (platform !== "darwin" || (modifiers & 2) === 0) return modifiers;
  return (modifiers & ~2) | 4;
}
