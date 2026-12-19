// The toolkits' web parts (pb#172): every built-in block's `engine/toolkit/src/<package>/<block>/web/index.tsx`
// (and a package's own `web/index.tsx`) exports `register(host)`. The build bundles them all as `toolkit-web`
// (scripts/build.ts), so the page names no toolkit and no block; this calls each one once.
//
// Then the parts of the toolkits installed beside this Simplicial (#400): `toolkit install` bundles each one's into
// its folder, and the page's own server lists and serves them (`/__paperboat/toolkits`). The kit's loader takes only
// those files, links their CSS and calls their register(host) after the built-in ones, so an installed toolkit's kind
// replaces a built-in one of the same name. Their bundles keep React and the kit external: the page's import map
// gives them its own copies (scripts/build.ts). main.tsx waits for `installedParts` before the first draw.
// They are loaded again (`reloadParts`) when a station says hello or the toolkits change: a module built after the page
// loaded places its toolkits' parts then (QA B1), and the Board draws with them (`usePartsVersion`). The kit's
// webPartsLoader takes each part once (paperboat-ui#279).
import { useWebPartsVersion, webPartsLoader, type WebPartLoad } from "@paperboatlab/ui/webparts";
import parts from "toolkit-web";
import { appUrl } from "../hubs.ts";
import { toolkitWebHost } from "./host.ts";

for (const [path, part] of parts) {
  if (typeof part.register === "function") part.register(toolkitWebHost);
  else console.warn(`${path}: a toolkit's web/index must export register(host)`);
}

/** The installed toolkits' parts, loaded; one that failed says why in the console (its kinds draw as the fallback). */
const installed = webPartsLoader({ list: appUrl("/__paperboat/toolkits"), host: toolkitWebHost });
const loadParts = (): Promise<WebPartLoad[]> =>
  typeof location === "undefined"
    ? Promise.resolve([])
    : installed.load().then((loads) => {
        for (const l of loads) if (l.error) console.warn(`toolkit ${l.error}`);
        return loads;
      });
export const installedParts: Promise<WebPartLoad[]> = loadParts();
/** The parts placed since the page loaded (a station's module built, a toolkit installed), loaded now. */
export const reloadParts = () => void loadParts();
/** Goes up with each part loaded: what draws faces reads it, so it draws again with them. */
export const usePartsVersion = () => useWebPartsVersion(installed);
