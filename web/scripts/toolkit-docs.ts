// npm run docs:toolkits -- <out> [--engine <paperboat-catalog>] [--catalog <package>=<file.json>]... [--src <dir>]
//                              [--title <title>] [<package>...]
// The toolkits' docs hub (toolkitDocs.ts, malachite#358) written to <out>, for `malachite hub site <out> <site> --check`.
// Each package's catalog is what `paperboat-catalog` prints for a descriptor importing it (--engine), or a file
// (--catalog); its prose is read from <src>/<package>/ (default engine/toolkit/src): docs/index.rst (or .md) and
// <block>/doc.rst (or .md), the built-in toolkits' own, as Markdown. With no package named, every package of <src> with a toolkit.toml. <out> must be new, empty or a
// hub this wrote before (which it replaces). Fails, writing nothing, when a block can't be drawn as its catalog says.
import { execFileSync } from "node:child_process";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { parseArgs } from "node:util";
import { type Catalog, kitThemes, sourceProse, type Toolkit, toolkitHub } from "./toolkitDocs.ts";

const root = path.join(import.meta.dirname, "../..");
const { values: o, positionals } = parseArgs({
  allowPositionals: true,
  options: {
    engine: { type: "string" },
    catalog: { type: "string", multiple: true, default: [] },
    src: { type: "string", default: path.join(root, "engine/toolkit/src") },
    title: { type: "string", default: "Simplicial toolkits" },
  },
});
const [out, ...named] = positionals;
if (!out)
  throw new Error("usage: toolkit-docs.ts <out> [--engine <paperboat-catalog>] [--catalog <package>=<file>]...");

const files = new Map(
  o.catalog.map((c) => {
    const at = c.indexOf("=");
    if (at < 1) throw new Error(`--catalog ${c}: give it as <package>=<file.json>`);
    return [c.slice(0, at), c.slice(at + 1)];
  }),
);
const packages = named.length
  ? named
  : files.size
    ? [...files.keys()]
    : fs
        .readdirSync(o.src)
        .filter((d) => fs.existsSync(path.join(o.src, d, "toolkit.toml")))
        .sort();

function catalogOf(name: string): Catalog {
  const file = files.get(name);
  if (file) return JSON.parse(fs.readFileSync(file, "utf8"));
  if (!o.engine) throw new Error(`${name}: no catalog (--catalog ${name}=<file>) and no --engine to make one`);
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), "toolkit-docs-"));
  try {
    const descriptor = path.join(dir, "descriptor.toml");
    fs.writeFileSync(descriptor, `domain = "docs"\nimport = [${JSON.stringify(name)}]\n`);
    return JSON.parse(execFileSync(o.engine, [descriptor], { encoding: "utf8", maxBuffer: 64 << 20 }));
  } finally {
    fs.rmSync(dir, { recursive: true, force: true });
  }
}

const toolkits: Toolkit[] = packages.map((name) => ({
  name,
  catalog: catalogOf(name),
  prose: sourceProse(path.join(o.src, name)),
}));
const hub = toolkitHub(toolkits, { title: o.title, themes: kitThemes() });

// <out>: new, empty, or ours (its hub.toml says h_toolkits), emptied first
const mine = path.join(out, ".malachite/hub.toml");
if (fs.existsSync(out) && fs.readdirSync(out).length) {
  if (!fs.existsSync(mine) || !/^id = "h_toolkits"$/m.test(fs.readFileSync(mine, "utf8")))
    throw new Error(`${out}: not empty, and not a toolkits hub this wrote; give a new or empty folder`);
  fs.rmSync(out, { recursive: true });
}
for (const [p, text] of hub) {
  fs.mkdirSync(path.dirname(path.join(out, p)), { recursive: true });
  fs.writeFileSync(path.join(out, p), text);
}
const blocks = [...hub.keys()].filter((p) => /\/blocks\/(?!index\.md)[^/]+\.md$/.test(p)).length;
console.log(`${packages.length} toolkits, ${blocks} blocks, to ${out}`);
