// The headless browser the e2e start. Apart from harness.ts, which checks the sandbox when it is imported, so a unit
// test can ask it about another machine (web/test/e2eBrowser.test.ts).
import { spawnSync } from "node:child_process";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";

/** The machine asked about: this one unless a test says otherwise. */
export type Machine = {
  env: NodeJS.ProcessEnv;
  platform: NodeJS.Platform;
  home: string;
  exists: (p: string) => boolean;
};
const here = (): Machine => ({
  env: process.env,
  platform: process.platform,
  home: os.homedir(),
  exists: fs.existsSync,
});

/** On macOS Chrome and Chromium are apps, not on PATH (#372): the system's Applications, then the user's. */
const macApps = (home: string) =>
  ["/Applications", path.join(home, "Applications")].flatMap((dir) => [
    path.join(dir, "Google Chrome.app/Contents/MacOS/Google Chrome"),
    path.join(dir, "Chromium.app/Contents/MacOS/Chromium"),
  ]);

/** The browser's command, and whether it is the Flatpak (its sandbox sees only the folders it is given): CHROME=<binary>,
 *  else chromium, chromium-browser or google-chrome on PATH, else macOS's apps, else the Flatpak org.chromium.Chromium. */
export function findBrowser(m: Machine = here()): [string, string[]] | null {
  // Playwright needs the executable path even when spawn could look up a command by name.
  const onPath = (name: string) => {
    for (const dir of (m.env.PATH ?? "").split(path.delimiter)) {
      if (!dir) continue;
      const file = path.resolve(dir, name);
      if (m.exists(file)) return file;
    }
    return null;
  };
  const override = m.env.CHROME;
  if (override) return [path.basename(override) === override ? (onPath(override) ?? override) : override, []];
  for (const name of ["chromium", "chromium-browser", "google-chrome"]) {
    const file = onPath(name);
    if (file) return [file, []];
  }
  if (m.platform === "darwin") for (const app of macApps(m.home)) if (m.exists(app)) return [app, []];
  const flatpak = onPath("flatpak");
  if (flatpak && spawnSync(flatpak, ["info", "org.chromium.Chromium"], { stdio: "ignore" }).status === 0)
    return [flatpak, ["run", "org.chromium.Chromium"]];
  return null;
}
