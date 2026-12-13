// reStructuredText to Markdown, for the prose the built-in toolkits keep in their folders (`docs/index.rst`, a block's
// `doc.rst`, `docs/blocks/<type>.rst`), which the Sphinx docs read and the toolkits' docs hub (a Malachite hub, plain
// Markdown) carries too. Only what those files use: section titles, paragraphs, bullet and numbered lists, literal
// blocks, `.. code-block::`, `.. list-table::`, `.. toctree::` (the hub makes its own), inline literals, emphasis and
// links. Anything else throws, naming the line, so a construct the converter lacks is never dropped without a word.

export type RstOptions = {
  /** The Markdown heading level of the first section style the text uses (1: `#`). */
  level?: number;
  /** What the text is, for an error. */
  file?: string;
};

const UNDERLINE = /^([=\-~^"'`#*+._:])\1{2,}\s*$/;
const indentOf = (s: string) => s.length - s.trimStart().length;

/** Inline markup: ``literal``, `text <url>`_ and `name`_ are links; *emphasis* and **strong** are Markdown's own. */
export function inline(text: string, file = "rst"): string {
  const parts = text.split(/(``[^`]+``)/);
  return parts
    .map((p, i) => {
      if (i % 2) return `\`${p.slice(2, -2)}\``; // a literal
      const out = p.replace(/`([^`<]+?)\s*<([^>`]+)>`_{1,2}/g, (_m, label: string, url: string) => {
        // a link inside the docs' own tree: a folder is its index (`../base/`)
        const to =
          /^[a-z][a-z0-9+.-]*:/i.test(url) || url.startsWith("#") || !url.endsWith("/") ? url : `${url}index.md`;
        return `[${label.trim().replace(/\s+/g, " ")}](${to})`;
      });
      if (/:[a-z]+:`/.test(out))
        throw new Error(`${file}: a role (${out.match(/:[a-z]+:`[^`]*`/)?.[0]}) is not converted`);
      if (/`[^`]+`_/.test(out))
        throw new Error(`${file}: a named link (${out.match(/`[^`]+`_/)?.[0]}) is not converted`);
      return out;
    })
    .join("");
}

/** Cells of a `.. list-table::` as a Markdown table. */
function listTable(lines: string[], file: string): string[] {
  let header = 0;
  const rows: string[][] = [];
  for (const raw of lines) {
    const line = raw.trim();
    if (!line) continue;
    const opt = line.match(/^:header-rows:\s*(\d+)$/);
    if (opt) header = Number(opt[1]);
    else if (/^:[a-z-]+:/.test(line))
      continue; // :widths:, :class:
    else if (line.startsWith("* - ")) rows.push([line.slice(4).trim()]);
    else if (line.startsWith("- ") && rows.length) rows[rows.length - 1].push(line.slice(2).trim());
    else if (rows.length) {
      const row = rows[rows.length - 1];
      row[row.length - 1] += ` ${line}`; // a cell's next line
    } else throw new Error(`${file}: a list-table is rows of "* - cell" and "- cell"; not: ${line}`);
  }
  if (!rows.length) return [];
  const width = Math.max(...rows.map((r) => r.length));
  const cell = (c = "") => inline(c, file).replace(/\|/g, "\\|");
  const row = (r: string[]) => `| ${Array.from({ length: width }, (_, i) => cell(r[i])).join(" | ")} |`;
  const head = header ? rows[0] : Array.from({ length: width }, () => "");
  return [
    row(head),
    `| ${Array.from({ length: width }, () => "---").join(" | ")} |`,
    ...rows.slice(header || 0).map(row),
  ];
}

/** The lines of an indented block that starts after `at`: the end index, and the lines dedented by their common indent. */
function block(lines: string[], at: number, parent: number): { end: number; body: string[] } {
  let end = at;
  while (end < lines.length && (!lines[end].trim() || indentOf(lines[end]) > parent)) end++;
  while (end > at && !lines[end - 1].trim()) end--;
  const body = lines.slice(at, end);
  const indent = Math.min(...body.filter((l) => l.trim()).map(indentOf), Infinity);
  return { end, body: body.map((l) => (l.trim() ? l.slice(Number.isFinite(indent) ? indent : 0) : "")) };
}

/** `text` (reStructuredText) as Markdown. */
export function rstToMarkdown(text: string, o: RstOptions = {}): string {
  const file = o.file ?? "rst";
  const base = o.level ?? 1;
  const lines = text.replace(/\r\n?/g, "\n").replace(/\t/g, "    ").split("\n");
  const out: string[] = [];
  const styles: string[] = []; // the underline characters in the order they first came: the nesting
  const blank = () => {
    if (out.length && out[out.length - 1] !== "") out.push("");
  };
  for (let i = 0; i < lines.length; i++) {
    const line = lines[i];
    if (!line.trim()) {
      blank();
      continue;
    }
    // a section title: a line, then its underline
    if (i + 1 < lines.length && !indentOf(line) && UNDERLINE.test(lines[i + 1]) && !UNDERLINE.test(line)) {
      const style = lines[i + 1].trim()[0];
      if (lines[i + 1].trim().length < line.trim().length)
        throw new Error(`${file}:${i + 2}: an underline shorter than its title`);
      if (!styles.includes(style)) styles.push(style);
      blank();
      out.push(`${"#".repeat(Math.min(6, base + styles.indexOf(style)))} ${inline(line.trim(), file)}`, "");
      i++;
      continue;
    }
    // a directive
    const directive = line.match(/^(\s*)\.\. ([a-z-]+)::\s*(.*)$/);
    if (directive) {
      const [, , name, arg] = directive;
      const { end, body } = block(lines, i + 1, indentOf(line));
      if (name === "toctree") {
        // the hub's own toctrees list the blocks
      } else if (name === "code-block" || name === "code") {
        const code = body
          .filter((l, k) => !(k < 3 && /^:[a-z-]+:/.test(l.trim())))
          .join("\n")
          .replace(/^\n+/, "");
        blank();
        out.push(`\`\`\`${arg.trim()}`, ...code.split("\n"), "```", "");
      } else if (name === "list-table") {
        blank();
        out.push(...listTable(body, file), "");
      } else {
        throw new Error(`${file}:${i + 1}: the directive ".. ${name}::" is not converted`);
      }
      i = end - 1;
      continue;
    }
    if (/^\s*\.\. /.test(line)) {
      // a comment (and the lines it holds)
      i = block(lines, i + 1, indentOf(line)).end - 1;
      continue;
    }
    // a paragraph (or a list), up to a blank line; ending in `::` it is followed by a literal block
    const para: string[] = [];
    let j = i;
    while (j < lines.length && lines[j].trim()) para.push(lines[j++]);
    const last = para[para.length - 1].replace(/\s+$/, "");
    let literal: string[] | undefined;
    if (last.endsWith("::")) {
      let k = j;
      while (k < lines.length && !lines[k].trim()) k++;
      if (k < lines.length && indentOf(lines[k]) > indentOf(para[0])) {
        const b = block(lines, k, indentOf(para[0]));
        literal = b.body;
        j = b.end;
      }
      para[para.length - 1] = last.endsWith(" ::") || last === "::" ? last.slice(0, -2).trimEnd() : last.slice(0, -1);
    }
    blank();
    const converted = inline(para.join("\n"), file); // as one: a link's label and address may be on two lines
    if (converted.trim()) out.push(converted);
    if (literal) out.push("", "```", ...literal, "```");
    out.push("");
    i = j - 1;
  }
  while (out.length && out[out.length - 1] === "") out.pop();
  return `${out.join("\n")}\n`;
}
