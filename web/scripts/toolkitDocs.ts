// The toolkits' docs as a Malachite hub (malachite#358, Malachite reader stage 11.10): a note per block, made from the
// toolkit's catalog (what `paperboat-catalog` prints for a descriptor importing it), with the block drawn by the kit's
// flowPreviewSvg on a one-block flow, light and dark (a `-light.svg` and its `-dark.svg` twin, which the reader shows
// as one picture in the reader's theme), so a block's picture is always the block as its descriptor says and never
// drifts from the code. Pure but for reading the kit's stylesheets; toolkit-docs.ts writes the hub.
//
//   index.md                      the toolkits, in a toctree
//   <package>/index.md            the toolkit: its docs/index.rst or .md when it has one, else its name; its blocks' page
//   <package>/blocks/index.md     every block, by group, in a toctree
//   <package>/blocks/<type>.md    the block: description, drawing, prose (<block>/doc.rst or .md), ports, params
//   <package>/blocks/<type>-light.svg, <type>-dark.svg
//
// Paths are the Sphinx site's (`toolkits/<package>/blocks/<type>.html`), so pages keep their addresses.
import fs from "node:fs";
import { createRequire } from "node:module";
import path from "node:path";
import { flowPreviewSvg } from "@paperboatlab/ui/flowpreview";
import { rstToMarkdown } from "./rst.ts";

export type CatalogPort = {
  id: string;
  type?: string;
  unit?: string;
  dimension?: number;
  components?: { id: string }[];
};
export type CatalogParam = { id: string; type?: string; default?: unknown; options?: string[]; unit?: string };
export type CatalogBlock = {
  type: string;
  label?: string;
  kind?: string;
  group?: string;
  description?: string;
  inputs?: CatalogPort[];
  outputs?: CatalogPort[];
  params?: CatalogParam[];
  ports_from?: string;
  inputs_from?: string;
  outputs_from?: string;
  feedthrough?: boolean;
  elementwise?: boolean;
  forms?: { name: string }[];
};
export type Catalog = { blocks: CatalogBlock[] };

/** A package's prose, read from its source folder `dir` (engine/toolkit/src/<package>): `docs/index.md` or
 *  `docs/index.rst`, and each block's `<block>/doc.md` or `<block>/doc.rst`, or `docs/blocks/<block>.rst` (a block that
 *  has no folder of its own). The reStructuredText the built-in toolkits keep, which Sphinx reads, becomes Markdown. */
export function sourceProse(dir: string): (file: string) => string | undefined {
  const read = (rel: string) => {
    const p = path.join(dir, rel);
    return fs.existsSync(p) ? fs.readFileSync(p, "utf8") : undefined;
  };
  const rst = (rel: string, level: number) => {
    const text = read(rel);
    return text === undefined ? undefined : rstToMarkdown(text, { level, file: path.join(dir, rel) });
  };
  return (file) => {
    const doc = file.match(/^(.+)\/doc\.md$/)?.[1];
    return (
      read(file) ??
      (file === "docs/index.md"
        ? rst("docs/index.rst", 1)
        : doc !== undefined
          ? (rst(`${doc}/doc.rst`, 2) ?? rst(`docs/blocks/${doc}.rst`, 2))
          : undefined)
    );
  };
}

/** A toolkit to document: its name, its catalog, and the prose written beside its blocks (`<package>/docs/index.md`
 *  and `<package>/<block>/doc.md`, read by `prose`; absent: none). */
export type Toolkit = { name: string; catalog: Catalog; prose?: (file: string) => string | undefined };

/** The hub: each file's path in it and its text. */
export type Hub = Map<string, string>;

/** A block's own blocks only: the catalog of a descriptor importing `name` also lists what every flow has (`group`'s
 *  inport and outport), documented with their own toolkit. */
export const blocksOf = (t: Toolkit) => t.catalog.blocks.filter((b) => (b.group ?? t.name) === t.name);

// Markdown text from the catalog: a table cell can't hold `|` or a line break, and nothing reads as markup
const md = (s: unknown) =>
  String(s ?? "")
    .replace(/([\\`*_[\]|<>])/g, "\\$1")
    .replace(/\s*\n\s*/g, " ");
// a heading's text as it is (the reader takes a note's title from it, escapes and all), on one line
const line = (s: string) => s.replace(/\s+/g, " ").trim();
const code = (s: string) => `\`${s.replace(/`/g, "'")}\``;
const table = (head: string[], rows: string[][]) =>
  [head, head.map(() => "---"), ...rows].map((r) => `| ${r.map((c) => c || "—").join(" | ")} |`).join("\n");
const title = (b: CatalogBlock) => b.label || b.type;

function portRows(ports: CatalogPort[]): string[][] {
  return ports.map((p) => [
    code(p.id),
    md(p.type ?? "signal"),
    md(p.unit ?? ""),
    md((p.components ?? []).map((c) => c.id).join(", ") || (p.dimension ? `× ${p.dimension}` : "")),
  ]);
}

function paramRow(p: CatalogParam): string[] {
  const d = p.default;
  const shown = d === undefined || d === "" ? "" : code(typeof d === "string" ? `"${d}"` : String(d));
  const notes = p.type === "enum" ? (p.options ?? []).map(code).join(", ") : md(p.unit ?? "");
  return [code(p.id), md(p.type ?? ""), shown, notes];
}

// a one-block sheet: the kit's plate (64px) with 24px each side for its ports; a caption's letter, at most (its 12px
// font at the plate's 0.85, a little wide)
const SHEET = 112,
  CAPTION_EM = 7,
  SCALE = 2,
  TOP = 24;

/** The block alone on a one-block flow, drawn by the kit as Simplicial draws a flow: its ports from the catalog. */
export function blockSvg(b: CatalogBlock): string {
  const svg = flowPreviewSvg(
    { nodes: [{ id: title(b), type: b.type, pos: [0, 0] }], edges: [] },
    {
      width: SHEET,
      label: `The ${title(b)} block`,
      ports: () => ({ ins: (b.inputs ?? []).map((p) => p.id), outs: (b.outputs ?? []).map((p) => p.id) }),
    },
  ).replace(/viewBox="0 0 (\d+) (\d+)" width="\d+" height="\d+"/, (_, w, h) => {
    // the sheet is as wide as the plate and its ports' room (the plate in its middle); a caption wider than that
    // widens it on both sides, so the block stays in the middle; the room over it for a frame's title (none here) left
    // out; shown at twice its size, as a page's figure
    const pad = Math.ceil(Math.max(0, title(b).length * CAPTION_EM + 8 - Number(w)) / 2),
      sw = Number(w) + 2 * pad;
    return `viewBox="${-pad} ${TOP} ${sw} ${Number(h) - TOP}" width="${sw * SCALE}" height="${(Number(h) - TOP) * SCALE}"`;
  });
  const ins = svg.match(/class="fp-svg-port fp-in"/g)?.length ?? 0,
    outs = svg.match(/class="fp-svg-port fp-out"/g)?.length ?? 0;
  if (!svg || ins !== (b.inputs ?? []).length || outs !== (b.outputs ?? []).length)
    throw new Error(
      `${b.type}: its drawing has ${ins} inputs and ${outs} outputs, its catalog ${(b.inputs ?? []).length} and ${(b.outputs ?? []).length}`,
    );
  return svg;
}

/** The drawing as a file in one theme: the kit's `fp-svg` rules (canvas.css) inside it, with that theme's colours
 *  and fonts (tokens.css's `.pb-paper-light` or `.pb-paper-dark`, a figure in a fixed theme), as an <img> can't
 *  read the page's stylesheet. */
export function themed(svg: string, theme: Theme): string {
  return svg.replace(/^<svg [^>]*>/, (open) => `${open}<style>${theme.css}</style>`);
}

export type Theme = { name: "light" | "dark"; css: string };

/** The two themes from the kit's stylesheets (`tokens.css`, `canvas/canvas.css`). */
export function themes(tokens: string, canvas: string): Theme[] {
  const strip = (css: string) => css.replace(/\/\*[\s\S]*?\*\//g, "");
  tokens = strip(tokens);
  const decls = (body: string) =>
    [...body.matchAll(/(--[\w-]+)\s*:\s*([^;]+);/g)].map((m) => [m[1], m[2].trim()] as [string, string]);
  const root = new Map<string, string>();
  for (const m of tokens.matchAll(/(?:^|\n):root\s*\{([^}]*)\}/g)) for (const [k, v] of decls(m[1])) root.set(k, v);
  const rules = [...strip(canvas).matchAll(/^\.fp-svg[^{]*\{[^}]*\}/gm)].map((m) => m[0].replace(/\s+/g, " "));
  if (!rules.length) throw new Error("the kit's canvas.css has no .fp-svg rules");
  return (["light", "dark"] as const).map((name) => {
    const paper = new RegExp(`\\.pb-paper-${name}\\s*\\{([^}]*)\\}`).exec(tokens);
    if (!paper) throw new Error(`the kit's tokens.css has no .pb-paper-${name}`);
    const vars = new Map([...root, ...decls(paper[1])]);
    const value = (v: string, depth = 0): string =>
      depth > 8 ? v : v.replace(/var\((--[\w-]+)\)/g, (all, k) => (vars.has(k) ? value(vars.get(k)!, depth + 1) : all));
    const used = new Set(rules.join(" ").match(/--[\w-]+/g));
    const missing = [...used].filter((k) => !vars.has(k));
    if (missing.length) throw new Error(`the kit's tokens.css has no ${missing.join(", ")}`);
    const own = [...used]
      .sort()
      .map((k) => `${k}:${value(vars.get(k)!)}`)
      .join(";");
    return { name, css: `.fp-svg{${own}} ${rules.join(" ")}` };
  });
}

/** The kit's two stylesheets, from the installed @paperboatlab/ui. */
export function kitThemes(): Theme[] {
  const src = path.dirname(createRequire(import.meta.url).resolve("@paperboatlab/ui/tokens.css"));
  const read = (f: string) => fs.readFileSync(path.join(src, f), "utf8");
  return themes(read("tokens.css"), read("canvas/canvas.css"));
}

function blockNote(t: Toolkit, b: CatalogBlock): string {
  const facts = [code(b.type), md(t.name)];
  if (b.feedthrough === false) facts.push("no feedthrough: a feedback loop may pass through it");
  if (b.elementwise) facts.push("element by element: vectors in, vectors out");
  const out = [`# ${line(title(b))}`, md(b.description ?? ""), facts.join(" · ")];
  out.push(`![The ${line(title(b)).replace(/[[\]\\]/g, "\\$&")} block, as Simplicial draws it](${b.type}-light.svg)`);
  if (b.forms && b.forms.length > 1)
    out.push(
      `Its ${code("form")} param picks its form, and the ports with it: ${b.forms.map((f) => code(f.name)).join(", ")}. Drawn in its first.`,
    );
  const prose = t.prose?.(`${b.type}/doc.md`)?.trim();
  if (prose) out.push(prose);
  const head = ["Port", "Type", "Unit", "Components"];
  const dynamic = { Inputs: b.inputs_from ?? b.ports_from, Outputs: b.outputs_from };
  for (const [name, ports] of [
    ["Inputs", b.inputs ?? []],
    ["Outputs", b.outputs ?? []],
  ] as const) {
    const from = dynamic[name];
    if (!ports.length && !from) continue;
    out.push(`## ${name}`);
    if (from) out.push(`Its ${code(from)} param sets them${ports.length ? "; by default:" : "."}`);
    if (ports.length) out.push(table(head, portRows(ports)));
  }
  if (b.params?.length) {
    out.push("## Parameters");
    out.push(table(["Param", "Type", "Default", "Options or unit"], b.params.map(paramRow)));
  }
  return `${out.filter(Boolean).join("\n\n")}\n`;
}

function blocksIndex(t: Toolkit, blocks: CatalogBlock[]): string {
  const out = ["# Blocks", `Every block of the ${md(t.name)} toolkit, from its catalog.`];
  out.push(
    table(
      ["Block", "Type", "What it does"],
      blocks.map((b) => [`[${md(title(b))}](${b.type}.md)`, code(b.type), md(b.description ?? "")]),
    ),
  );
  out.push(`\`\`\`toctree\n${blocks.map((b) => `[[${t.name}/blocks/${b.type}]]`).join("\n")}\n\`\`\``);
  return `${out.join("\n\n")}\n`;
}

function toolkitIndex(t: Toolkit): string {
  const own = t.prose?.("docs/index.md")?.trim();
  const toc = `\`\`\`toctree\n[[${t.name}/blocks/index]]\n\`\`\``;
  return `${own ?? `# ${line(t.name)}\n\nThe ${md(t.name)} toolkit's blocks.`}\n\n${toc}\n`;
}

/** The docs hub of `toolkits`: every file's path and text. `title` names the hub (its reader's bar). Throws when a
 *  block can't be drawn as its catalog says. */
export function toolkitHub(toolkits: Toolkit[], o: { title: string; themes: Theme[] }): Hub {
  const hub: Hub = new Map();
  hub.set(".malachite/hub.toml", `id = "h_toolkits"\nname = ${JSON.stringify(o.title)}\nschema = 3\n`);
  hub.set(".malachite/reader.toml", `title = ${JSON.stringify(o.title)}\n`);
  const list = toolkits.map((t) => [`[${md(t.name)}](${t.name}/index.md)`, String(blocksOf(t).length)]);
  hub.set(
    "index.md",
    `# ${line(o.title)}\n\nEach toolkit's blocks, drawn and listed from its catalog.\n\n${table(["Toolkit", "Blocks"], list)}\n\n` +
      `\`\`\`toctree\n${toolkits.map((t) => `[[${t.name}/index]]`).join("\n")}\n\`\`\`\n`,
  );
  for (const t of toolkits) {
    const blocks = blocksOf(t);
    hub.set(`${t.name}/index.md`, toolkitIndex(t));
    hub.set(`${t.name}/blocks/index.md`, blocksIndex(t, blocks));
    for (const b of blocks) {
      const svg = blockSvg(b);
      hub.set(`${t.name}/blocks/${b.type}.md`, blockNote(t, b));
      for (const theme of o.themes) hub.set(`${t.name}/blocks/${b.type}-${theme.name}.svg`, `${themed(svg, theme)}\n`);
    }
  }
  return hub;
}
